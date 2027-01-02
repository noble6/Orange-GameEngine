#include "engine/core/Programs.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <map>
#else
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <fstream>

extern char** environ;
#endif

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <system_error>

namespace orange::programs {

#ifdef _WIN32

namespace {

std::map<int, HANDLE>& started() {
    static std::map<int, HANDLE> all;
    return all;
}

// As the other side takes a line apart again: quotes around it, and backslashes doubled where a quote follows.
std::string quoted(const std::string& word) {
    std::string out = "\"";
    std::size_t slashes = 0;
    for (const char c : word) {
        if (c == '\\') {
            ++slashes;
            continue;
        }
        out.append(c == '"' ? slashes * 2 + 1 : slashes, '\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, '\\');
    return out + '"';
}

int finish(std::map<int, HANDLE>::iterator at) {
    DWORD code = 1;
    GetExitCodeProcess(at->second, &code);
    CloseHandle(at->second);
    started().erase(at);
    return code >= 0xC0000000u ? -1 : static_cast<int>(code);  // Those are crashes.
}

}  // namespace

int start(const std::vector<std::string>& words, const std::string& log, std::string& trouble) {
    std::string line;
    for (const std::string& w : words) line += (line.empty() ? "" : " ") + quoted(w);
    STARTUPINFOEXA how{};
    how.StartupInfo.cb = sizeof how;
    HANDLE file = INVALID_HANDLE_VALUE;
    std::vector<char> space;
    if (!log.empty()) {
        SECURITY_ATTRIBUTES shared{sizeof shared, nullptr, TRUE};
        file = CreateFileA(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &shared, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            how.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
            how.StartupInfo.hStdOutput = how.StartupInfo.hStdError = file;
            // This one and nothing else that happens to be open.
            SIZE_T size = 0;
            InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
            space.resize(size);
            how.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(space.data());
            InitializeProcThreadAttributeList(how.lpAttributeList, 1, 0, &size);
            UpdateProcThreadAttribute(how.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &file, sizeof file, nullptr, nullptr);
        }
    }
    const bool logged = file != INVALID_HANDLE_VALUE;
    PROCESS_INFORMATION made{};
    const BOOL good = CreateProcessA(words[0].c_str(), line.data(), nullptr, nullptr, logged, logged ? EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW : 0, nullptr, nullptr, &how.StartupInfo, &made);
    if (!good) trouble = std::system_category().message(static_cast<int>(GetLastError()));
    if (logged) {
        DeleteProcThreadAttributeList(how.lpAttributeList);
        CloseHandle(file);
    }
    if (!good) return 0;
    CloseHandle(made.hThread);
    const int id = static_cast<int>(made.dwProcessId);
    started()[id] = made.hProcess;
    return id;
}

bool ended(int id, int* code) {
    const auto at = started().find(id);
    if (at == started().end()) return true;
    if (WaitForSingleObject(at->second, 0) == WAIT_TIMEOUT) return false;
    const int c = finish(at);
    if (code != nullptr) *code = c;
    return true;
}

int wait(int id) {
    const auto at = started().find(id);
    if (at == started().end()) return -1;
    WaitForSingleObject(at->second, INFINITE);
    return finish(at);
}

void stop(int id) {
    if (const auto at = started().find(id); at != started().end()) TerminateProcess(at->second, 1);
}

bool run(const std::string& line, std::string& output) {
    FILE* pipe = _popen(("\"" + line + "\"").c_str(), "r");  // The shell takes the outer quotes away.
    if (pipe == nullptr) return false;
    char part[512];
    while (std::fgets(part, sizeof part, pipe) != nullptr) output += part;
    return _pclose(pipe) == 0;
}

int self() { return static_cast<int>(GetCurrentProcessId()); }

bool running(int id) {
    const HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(id));
    if (h == nullptr) return GetLastError() == ERROR_ACCESS_DENIED;
    const bool yes = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    CloseHandle(h);
    return yes;
}

std::string mark(int id) {
    const HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(id));
    if (h == nullptr) return {};
    FILETIME made{}, other{};
    const BOOL good = GetProcessTimes(h, &made, &other, &other, &other);
    CloseHandle(h);
    return good ? std::to_string(static_cast<unsigned long long>(made.dwHighDateTime) << 32 | made.dwLowDateTime) : std::string();
}

bool canRun(const std::string& file) {
    std::error_code ec;
    return std::filesystem::is_regular_file(file, ec);
}

std::string home() {
    const char* h = std::getenv("USERPROFILE");
    return h != nullptr ? h : "";
}

void setVariable(const char* name, const std::string& value) { _putenv_s(name, value.c_str()); }

#else

namespace {

int codeOf(int status) { return WIFEXITED(status) ? WEXITSTATUS(status) : -1; }

}  // namespace

int start(const std::vector<std::string>& words, const std::string& log, std::string& trouble) {
    std::vector<std::string> own = words;
    std::vector<char*> raw;
    for (std::string& w : own) raw.push_back(w.data());
    raw.push_back(nullptr);
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    if (!log.empty()) {
        posix_spawn_file_actions_addopen(&files, STDOUT_FILENO, log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        posix_spawn_file_actions_adddup2(&files, STDOUT_FILENO, STDERR_FILENO);
    }
    pid_t id = 0;
    const int error = posix_spawn(&id, own[0].c_str(), &files, nullptr, raw.data(), environ);
    posix_spawn_file_actions_destroy(&files);
    if (error == 0) return id;
    trouble = std::generic_category().message(error);
    return 0;
}

bool ended(int id, int* code) {
    int status = 0;
    const pid_t r = waitpid(id, &status, WNOHANG);
    if (r == 0) return false;
    if (code != nullptr) *code = r == id ? codeOf(status) : -1;
    return true;
}

int wait(int id) {
    int status = 0;
    while (waitpid(id, &status, 0) != id) {
        if (errno != EINTR) return -1;
    }
    return codeOf(status);
}

void stop(int id) { kill(id, SIGKILL); }

bool run(const std::string& line, std::string& output) {
    FILE* pipe = popen(line.c_str(), "r");
    if (pipe == nullptr) return false;
    char part[512];
    while (std::fgets(part, sizeof part, pipe) != nullptr) output += part;
    return pclose(pipe) == 0;
}

int self() { return static_cast<int>(getpid()); }

bool running(int id) { return kill(id, 0) == 0 || errno == EPERM; }

// Ids start over when the computer does.
std::string mark(int) {
    std::ifstream in("/proc/sys/kernel/random/boot_id");
    std::string id;
    in >> id;
    return id;
}

bool canRun(const std::string& file) {
    std::error_code ec;
    return std::filesystem::is_regular_file(file, ec) && access(file.c_str(), X_OK) == 0;
}

std::string home() {
    const char* h = std::getenv("HOME");
    return h != nullptr ? h : "";
}

void setVariable(const char* name, const std::string& value) {
    if (value.empty()) unsetenv(name);
    else setenv(name, value.c_str(), 1);
}

#endif

}  // namespace orange::programs
