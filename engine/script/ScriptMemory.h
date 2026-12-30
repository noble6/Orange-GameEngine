#pragma once
// Memory for one Lua state. Scripts make and drop small tables all the time, two pieces of memory for every vector.
// Pieces up to 256 bytes come from lists of free pieces of the same size, without a lock or a search.

#include <array>
#include <cstddef>
#include <memory>
#include <vector>

namespace orange {

class ScriptMemory {
public:
    // What lua_newstate wants. pool: the ScriptMemory.
    static void* allocate(void* pool, void* old, std::size_t oldSize, std::size_t size);
    std::size_t reserved() const { return blocks_.size() * kBlock; }  // Bytes.

private:
    static constexpr std::size_t kStep = 16;
    static constexpr std::size_t kLargest = 256;
    static constexpr std::size_t kBlock = 64 * 1024;
    struct Free {
        Free* next;
    };
    void* take(std::size_t size);
    void give(void* piece, std::size_t size);

    std::array<Free*, kLargest / kStep> free_{};
    std::vector<std::unique_ptr<std::byte[]>> blocks_;
    std::byte* next_ = nullptr;
    std::size_t left_ = 0;
};

}  // namespace orange
