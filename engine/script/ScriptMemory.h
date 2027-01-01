#pragma once
// Memory for one Lua state. Scripts make and drop small tables all the time, two pieces of memory for every vector.
// Pieces up to 256 bytes come from lists of free pieces of the same size, without a lock or a search, larger ones from
// lists for each power of two.
//
// Nothing is given back while the state is there. So everything that scripts know can be kept as plain bytes and be put
// back to where it was, pointers included.

#include <array>
#include <cstddef>
#include <memory>
#include <vector>

namespace orange {

class ScriptMemory {
public:
    // What lua_newstate wants. pool: the ScriptMemory.
    static void* allocate(void* pool, void* old, std::size_t oldSize, std::size_t size);
    std::size_t reserved() const { return reserved_; }  // Bytes.

    // The address sanitizer only sees mistakes in memory that it hands out itself, so there this is off. Then there
    // are no images. Counts for states that are made from then on.
    static bool pooled;

private:
    static constexpr std::size_t kStep = 16;
    static constexpr std::size_t kLargest = 256;
    static constexpr std::size_t kBlock = 64 * 1024;
    static constexpr std::size_t kSmallLists = kLargest / kStep;
    static constexpr std::size_t kLists = kSmallLists + 40;
    struct Free {
        Free* next;
    };
    struct Block {
        std::shared_ptr<std::byte[]> bytes;
        std::size_t size = 0;
    };
    struct Lists {
        std::array<Free*, kLists> free{};
        std::byte* next = nullptr;
        std::size_t left = 0;
    };

public:
    struct Image {
        std::vector<Block> blocks;
        Lists lists;
        std::vector<std::byte> bytes;  // Of all blocks, one after another.
    };
    bool keep(Image& out) const;  // Makes use of the memory that the image has already.
    void putBack(const Image& image);

private:
    static std::size_t listOf(std::size_t size);
    static std::size_t sizeOf(std::size_t list) { return list < kSmallLists ? (list + 1) * kStep : std::size_t{512} << (list - kSmallLists); }
    std::byte* block(std::size_t size);
    void* take(std::size_t list);
    void give(void* piece, std::size_t list);

    const bool pooled_ = pooled;
    Lists lists_;
    std::vector<Block> blocks_;
    std::vector<Block> spare_;  // Came after an image that was put back. Another image may still know them.
    std::size_t reserved_ = 0;
};

}  // namespace orange
