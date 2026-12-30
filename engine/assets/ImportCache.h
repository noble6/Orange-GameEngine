#pragma once
// Results of slow imports, kept on disk under the hash of what they were made from. All projects share one folder,
// and an exported game brings its own.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace orange {

class ImportCache {
public:
    // $ORANGE_CACHE, or orange in $XDG_CACHE_HOME or ~/.cache. Empty if there is no place to write.
    static const std::filesystem::path& directory();
    static std::uint64_t hash(const void* data, std::size_t bytes, std::uint64_t seed = 0);

    // Where the result with this key is, or would be.
    static std::filesystem::path place(std::uint64_t key, const char* extension);
    static bool write(const std::filesystem::path& to, std::initializer_list<std::span<const std::byte>> parts);

    // Which key belongs to a file, without reading it: valid while its size and date stay the same.
    static std::optional<std::uint64_t> known(const std::filesystem::path& file, const std::string& use);
    static void remember(const std::filesystem::path& file, const std::string& use, std::uint64_t key);

    // The same for games that were exported. Files are named by their path in the project and trusted as they are.
    static std::filesystem::path shipped(const std::filesystem::path& root, const std::string& name, const char* extension);

    static void use(const std::filesystem::path& result);  // Remembers that it is still needed.
    // Deletes what was not used for the longest time until the folder is smaller than this.
    static void trim(std::uint64_t bytes);
};

}  // namespace orange
