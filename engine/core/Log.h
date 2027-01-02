#pragma once

#include <mutex>
#include <string>
#include <vector>

#ifdef __MINGW32__
#define ORANGE_PRINTF gnu_printf  // What is used here knows %zu, unlike what Windows has.
#else
#define ORANGE_PRINTF printf
#endif

namespace orange {

enum class LogLevel { Info, Warning, Error };

struct LogEntry {
    LogLevel level = LogLevel::Info;
    std::string text;
    int repeat = 1;
};

// Process wide log. Everything goes to stderr and into a bounded history the editor console reads.
class Log {
public:
    static void write(LogLevel level, const char* fmt, ...) __attribute__((format(ORANGE_PRINTF, 2, 3)));
    static void clear();
    static std::vector<LogEntry> snapshot();
    static int errorCount();
    static thread_local class Reruns* reruns;  // Set while ticks may run twice.

private:
    static Log& instance();
    std::mutex mutex_;
    std::vector<LogEntry> entries_;
    int errors_ = 0;
};

}  // namespace orange

#define ORANGE_INFO(...) ::orange::Log::write(::orange::LogLevel::Info, __VA_ARGS__)
#define ORANGE_WARN(...) ::orange::Log::write(::orange::LogLevel::Warning, __VA_ARGS__)
#define ORANGE_ERROR(...) ::orange::Log::write(::orange::LogLevel::Error, __VA_ARGS__)
