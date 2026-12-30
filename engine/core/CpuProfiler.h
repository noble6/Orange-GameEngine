#pragma once

#include <chrono>
#include <vector>

namespace orange {

struct CpuScope {
    const char* name = "";
    int depth = 0;
    double startMs = 0.0;
    double durationMs = 0.0;
};

// Records nested scopes for one frame at a time. Main thread only.
class CpuProfiler {
public:
    static CpuProfiler& get() {
        static CpuProfiler profiler;
        return profiler;
    }

    void beginFrame() {
        last_.swap(current_);
        current_.clear();
        depth_ = 0;
        frameStart_ = Clock::now();
    }

    std::size_t push(const char* name) {
        current_.push_back(CpuScope{name, depth_++, now(), 0.0});
        return current_.size() - 1;
    }

    void pop(std::size_t index) {
        --depth_;
        if (index < current_.size()) {
            current_[index].durationMs = now() - current_[index].startMs;
        }
    }

    const std::vector<CpuScope>& lastFrame() const { return last_; }

private:
    using Clock = std::chrono::steady_clock;
    double now() const { return std::chrono::duration<double, std::milli>(Clock::now() - frameStart_).count(); }

    std::vector<CpuScope> current_;
    std::vector<CpuScope> last_;
    int depth_ = 0;
    Clock::time_point frameStart_ = Clock::now();
};

struct CpuScopeGuard {
    explicit CpuScopeGuard(const char* name) : index(CpuProfiler::get().push(name)) {}
    ~CpuScopeGuard() { CpuProfiler::get().pop(index); }
    CpuScopeGuard(const CpuScopeGuard&) = delete;
    CpuScopeGuard& operator=(const CpuScopeGuard&) = delete;
    std::size_t index;
};

}  // namespace orange

#define ORANGE_CONCAT_(a, b) a##b
#define ORANGE_CONCAT(a, b) ORANGE_CONCAT_(a, b)
#define ORANGE_PROFILE(name) ::orange::CpuScopeGuard ORANGE_CONCAT(profileScope, __LINE__)(name)
