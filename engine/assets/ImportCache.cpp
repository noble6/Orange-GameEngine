#include "engine/assets/ImportCache.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>

#include "engine/core/Log.h"
#include "engine/core/Files.h"

#ifdef _WIN32
#include <process.h>
#define ORANGE_GETPID _getpid
#else
#include <unistd.h>
#define ORANGE_GETPID getpid
#endif

namespace fs = std::filesystem;

namespace orange {
namespace {

std::string hex(std::uint64_t v) {
    char text[17];
    std::snprintf(text, sizeof text, "%016llx", static_cast<unsigned long long>(v));
    return text;
}

std::uint64_t mix(std::uint64_t a, std::uint64_t b) {
    a = (a ^ b) * 0x9E3779B97F4A7C15ull;
    a ^= a >> 32;
    a *= 0xD6E8FEB86659FD93ull;
    return a ^ a >> 29;
}

// What a file looks like from outside.
bool look(const fs::path& file, std::uint64_t& size, std::int64_t& date) {
    std::error_code ec;
    size = fs::file_size(file, ec);
    if (ec) return false;
    date = static_cast<std::int64_t>(fs::last_write_time(file, ec).time_since_epoch().count());
    return !ec;
}

fs::path stamp(const fs::path& file, const std::string& use) {
    std::error_code ec;
    const std::string text = fs::absolute(file, ec).lexically_normal().generic_string() + "|" + use;
    return ImportCache::place(ImportCache::hash(text.data(), text.size(), 77), ".ref");
}

}  // namespace

const fs::path& ImportCache::directory() {
    static const fs::path folder = [] {
        const auto env = [](const char* name) {
            const char* v = std::getenv(name);
            return fs::path(v != nullptr ? v : "");
        };
        fs::path p = env("ORANGE_CACHE");
        if (p.empty() && !env("XDG_CACHE_HOME").empty()) p = env("XDG_CACHE_HOME") / "orange";
        if (p.empty() && !env("LOCALAPPDATA").empty()) p = env("LOCALAPPDATA") / "Orange" / "Cache";
        if (p.empty() && !env("HOME").empty()) p = env("HOME") / ".cache" / "orange";
        if (p.empty()) return p;
        std::error_code ec;
        fs::create_directories(p, ec);
        if (!fs::is_directory(p, ec)) {
            ORANGE_WARN("No import cache: cannot use %s. Every start imports everything again", p.string().c_str());
            p.clear();
        }
        return p;
    }();
    return folder;
}

std::uint64_t ImportCache::hash(const void* data, std::size_t bytes, std::uint64_t seed) {
    // Four lanes, so the processor can work on them at once. Several gigabytes per second.
    const auto* p = static_cast<const std::uint8_t*>(data);
    std::uint64_t lane[4] = {seed ^ 0x243F6A8885A308D3ull, seed ^ 0x13198A2E03707344ull, seed ^ 0xA4093822299F31D0ull, seed ^ 0x082EFA98EC4E6C89ull};
    std::size_t left = bytes;
    for (; left >= 32; left -= 32, p += 32) {
        for (int i = 0; i < 4; ++i) {
            std::uint64_t v;
            std::memcpy(&v, p + i * 8, 8);
            lane[i] = (lane[i] ^ v) * 0x9E3779B97F4A7C15ull;
            lane[i] ^= lane[i] >> 31;
        }
    }
    std::uint8_t rest[32] = {};
    if (left > 0) std::memcpy(rest, p, left);
    std::uint64_t h = mix(bytes, seed);
    for (int i = 0; i < 4; ++i) {
        std::uint64_t v;
        std::memcpy(&v, rest + i * 8, 8);
        h = mix(h, mix(lane[i], v));
    }
    return h;
}

fs::path ImportCache::place(std::uint64_t key, const char* extension) {
    if (directory().empty()) return {};
    const std::string name = hex(key);
    return directory() / name.substr(0, 2) / (name + extension);
}

bool ImportCache::write(const fs::path& to, std::initializer_list<std::span<const std::byte>> parts) {
    if (to.empty()) return false;
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    // Several programs may import the same thing at once. Whoever is last wins, and nobody sees half a file.
    static std::atomic<unsigned> count{0};
    const fs::path next = to.string() + "." + std::to_string(ORANGE_GETPID()) + "." + std::to_string(count++);
    bool ok = false;
    {
        std::ofstream out(next, std::ios::binary);
        for (const auto& part : parts) out.write(reinterpret_cast<const char*>(part.data()), static_cast<std::streamsize>(part.size()));
        ok = static_cast<bool>(out.flush());
    }
    if (ok) replaceFile(next, to, ec);
    if (!ok || ec) {
        fs::remove(next, ec);
        return false;
    }
    return true;
}

std::optional<std::uint64_t> ImportCache::known(const fs::path& file, const std::string& use) {
    std::uint64_t now[3] = {};
    std::int64_t date = 0;
    if (!look(file, now[0], date)) return std::nullopt;
    std::uint64_t then[3] = {};
    std::ifstream in(stamp(file, use), std::ios::binary);
    if (!in.read(reinterpret_cast<char*>(then), sizeof then)) return std::nullopt;
    if (then[0] != now[0] || then[1] != static_cast<std::uint64_t>(date)) return std::nullopt;
    return then[2];
}

void ImportCache::remember(const fs::path& file, const std::string& use, std::uint64_t key) {
    std::uint64_t data[3] = {0, 0, key};
    std::int64_t date = 0;
    if (!look(file, data[0], date)) return;
    data[1] = static_cast<std::uint64_t>(date);
    write(stamp(file, use), {std::as_bytes(std::span(data))});
}

fs::path ImportCache::shipped(const fs::path& root, const std::string& name, const char* extension) {
    return root / "cache" / (hex(hash(name.data(), name.size(), 78)) + extension);
}

void ImportCache::use(const fs::path& result) {
    std::error_code ec;
    const auto now = fs::file_time_type::clock::now();
    if (now - fs::last_write_time(result, ec) > std::chrono::hours(24) && !ec) fs::last_write_time(result, now, ec);
}

void ImportCache::trim(std::uint64_t limit) {
    struct Item {
        fs::path path;
        std::uint64_t bytes;
        fs::file_time_type used;
    };
    std::error_code ec;
    if (directory().empty()) return;
    std::vector<Item> items;
    std::uint64_t total = 0;
    for (auto it = fs::recursive_directory_iterator(directory(), ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const std::string x = it->path().extension().string();
        const std::string name = it->path().stem().string();
        std::error_code e;
        // Only what an import put here, in case somebody chose a folder that holds other things.
        if (!it->is_regular_file(e) || (x != ".ogt" && x != ".mesh") || name.size() != 16 || name.find_first_not_of("0123456789abcdef") != std::string::npos ||
            it->path().parent_path().filename().string() != name.substr(0, 2)) continue;
        items.push_back({it->path(), it->file_size(e), it->last_write_time(e)});
        total += items.back().bytes;
    }
    if (total <= limit) return;
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.used < b.used; });
    for (const Item& i : items) {
        if (total <= limit * 3 / 4) break;
        if (fs::remove(i.path, ec)) total -= i.bytes;
    }
}

}  // namespace orange
