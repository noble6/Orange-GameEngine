#include "engine/core/Jobs.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace orange {
namespace {

struct Pool {
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<std::function<void()>> urgent;  // Parts of a loop that somebody waits for.
    std::deque<std::function<void()>> queue;
    std::vector<std::thread> threads;
    bool stop = false;

    Pool() {
        // One core stays free for the frame.
        const unsigned cores = std::thread::hardware_concurrency();
        const unsigned count = std::clamp(cores > 2 ? cores - 2 : 1u, 1u, 24u);
        for (unsigned i = 0; i < count; ++i) threads.emplace_back([this] { work(); });
    }
    ~Pool() {
        {
            const std::lock_guard lock(mutex);
            stop = true;
            queue.clear();
        }
        wake.notify_all();
        for (std::thread& t : threads) t.join();
    }
    void add(std::deque<std::function<void()>>& to, std::function<void()> job) {
        {
            const std::lock_guard lock(mutex);
            to.push_back(std::move(job));
        }
        wake.notify_one();
    }
    void work() {
        std::unique_lock lock(mutex);
        while (true) {
            wake.wait(lock, [this] { return stop || !urgent.empty() || !queue.empty(); });
            if (stop) return;
            std::deque<std::function<void()>>& from = urgent.empty() ? queue : urgent;
            const std::function<void()> job = std::move(from.front());
            from.pop_front();
            lock.unlock();
            job();
            lock.lock();
        }
    }
};

Pool& pool() {
    static Pool p;
    return p;
}

}  // namespace

int Jobs::workers() { return static_cast<int>(pool().threads.size()); }

void Jobs::run(std::function<void()> job) {
    Pool& p = pool();
    p.add(p.queue, std::move(job));
}

void Jobs::parallel(std::size_t count, const std::function<void(std::size_t)>& body) {
    if (count == 0) return;
    // Helpers that start after the loop is over find nothing left, so nobody has to wait for them to begin.
    struct Loop {
        std::atomic<std::size_t> next{0};
        std::atomic<std::size_t> done{0};
        std::mutex mutex;
        std::condition_variable finished;
    };
    const auto loop = std::make_shared<Loop>();
    const std::function<void(std::size_t)>* call = &body;
    const auto work = [loop, count, call] {
        for (std::size_t i = loop->next++; i < count; i = loop->next++) {
            (*call)(i);
            if (++loop->done == count) {
                const std::lock_guard lock(loop->mutex);
                loop->finished.notify_all();
            }
        }
    };
    Pool& p = pool();
    const std::size_t helpers = std::min(count - 1, p.threads.size());
    for (std::size_t i = 0; i < helpers; ++i) p.add(p.urgent, work);
    work();
    std::unique_lock lock(loop->mutex);
    loop->finished.wait(lock, [&] { return loop->done == count; });
}

}  // namespace orange
