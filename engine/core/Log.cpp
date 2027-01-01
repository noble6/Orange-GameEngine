#include "engine/core/Log.h"

#include "engine/core/Reruns.h"

#include <cstdarg>
#include <cstdio>

namespace orange {

thread_local Reruns* Log::reruns = nullptr;

Log& Log::instance() {
    static Log log;
    return log;
}

void Log::write(LogLevel level, const char* fmt, ...) {
    char buffer[4096];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);
    if (reruns != nullptr) {
        const bool known = reruns->find(buffer).has_value();
        reruns->add(buffer);
        if (known) return;
    }

    Log& log = instance();
    const std::lock_guard<std::mutex> lock(log.mutex_);
    static const char* kTags[] = {"info", "warn", "error"};
    std::fprintf(stderr, "[%s] %s\n", kTags[static_cast<int>(level)], buffer);
    if (level == LogLevel::Error) {
        ++log.errors_;
    }
    if (!log.entries_.empty() && log.entries_.back().text == buffer && log.entries_.back().level == level) {
        ++log.entries_.back().repeat;
        return;
    }
    if (log.entries_.size() >= 2000) {
        log.entries_.erase(log.entries_.begin(), log.entries_.begin() + 500);
    }
    log.entries_.push_back(LogEntry{level, buffer, 1});
}

void Log::clear() {
    Log& log = instance();
    const std::lock_guard<std::mutex> lock(log.mutex_);
    log.entries_.clear();
}

std::vector<LogEntry> Log::snapshot() {
    Log& log = instance();
    const std::lock_guard<std::mutex> lock(log.mutex_);
    return log.entries_;
}

int Log::errorCount() {
    Log& log = instance();
    const std::lock_guard<std::mutex> lock(log.mutex_);
    return log.errors_;
}

}  // namespace orange
