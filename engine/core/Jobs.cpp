#include "engine/core/Jobs.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif

namespace orange {
namespace {

void pause() {
#if defined(__x86_64__) || defined(_M_X64)
    _mm_pause();
#endif
}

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

void Jobs::stages(const std::vector<std::uint32_t>& blocks, const std::function<void(std::uint32_t, std::uint32_t)>& body) {
    struct Team {
        std::vector<std::uint32_t> blocks;
        const std::function<void(std::uint32_t, std::uint32_t)>* body;
        alignas(64) std::atomic<std::uint64_t> next{0};  // The stage in the upper half, its next block in the lower.
        alignas(64) std::atomic<std::uint32_t> done{0};
    };
    const auto team = std::make_shared<Team>();
    team->blocks = blocks;
    team->body = &body;
    // Takes blocks of the stage that is on. False if there are none left for now.
    const auto help = [](Team& t) {
        const std::uint64_t seen = t.next.load(std::memory_order_acquire);
        const auto free = [&](std::uint64_t n) { return (n >> 32) < t.blocks.size() && static_cast<std::uint32_t>(n) < t.blocks[n >> 32]; };
        if (!free(seen)) return false;
        const std::uint64_t mine = t.next.fetch_add(1, std::memory_order_acq_rel);
        if (!free(mine)) return false;
        (*t.body)(static_cast<std::uint32_t>(mine >> 32), static_cast<std::uint32_t>(mine));
        t.done.fetch_add(1, std::memory_order_acq_rel);
        return true;
    };
    const auto rest = [](int& idle) {
        if (++idle < 2000) pause();
        else std::this_thread::yield();
    };
    Pool& p = pool();
    // More threads than this mostly wait for memory.
    const std::size_t helpers = std::min<std::size_t>(p.threads.size() / 2, 7);
    for (std::size_t i = 0; i < helpers; ++i) {
        p.add(p.urgent, [team, help, rest] {
            int idle = 0;
            while ((team->next.load(std::memory_order_acquire) >> 32) < team->blocks.size()) {
                if (help(*team)) idle = 0;
                else rest(idle);
            }
        });
    }
    for (std::size_t s = 0; s < blocks.size(); ++s) {
        while (help(*team)) {}
        for (int idle = 0; team->done.load(std::memory_order_acquire) != blocks[s];) rest(idle);
        team->done.store(0, std::memory_order_relaxed);
        team->next.store(static_cast<std::uint64_t>(s + 1) << 32, std::memory_order_release);
    }
}

}  // namespace orange
