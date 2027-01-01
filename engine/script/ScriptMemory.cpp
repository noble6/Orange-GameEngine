#include "engine/script/ScriptMemory.h"

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <new>
#include <unordered_set>

namespace orange {

#if defined(__SANITIZE_ADDRESS__)
bool ScriptMemory::pooled = false;
#else
bool ScriptMemory::pooled = true;
#endif

std::size_t ScriptMemory::listOf(std::size_t size) {
    return size <= kLargest ? (size - 1) / kStep : kSmallLists + static_cast<std::size_t>(std::bit_width(size - 1)) - 9;
}

std::byte* ScriptMemory::block(std::size_t size) {
    const auto it = std::find_if(spare_.begin(), spare_.end(), [&](const Block& b) { return b.size == size; });
    if (it != spare_.end()) {
        blocks_.push_back(std::move(*it));
        spare_.erase(it);
        std::memset(blocks_.back().bytes.get(), 0, size);  // As it was when it was new.
        return blocks_.back().bytes.get();
    }
    std::byte* bytes = new (std::nothrow) std::byte[size]();
    if (bytes == nullptr) return nullptr;
    blocks_.push_back({std::shared_ptr<std::byte[]>(bytes), size});
    reserved_ += size;
    return bytes;
}

void* ScriptMemory::take(std::size_t list) {
    if (Free* f = lists_.free[list]; f != nullptr) {
        lists_.free[list] = f->next;
        return f;
    }
    const std::size_t whole = sizeOf(list);
    if (whole > kBlock / 4) return block(whole);
    if (lists_.left < whole) {
        while (lists_.left >= kStep) {  // What is left of the block is still good for something small.
            const std::size_t rest = std::min(lists_.left, kLargest);
            give(lists_.next, rest / kStep - 1);
            lists_.next += rest;
            lists_.left -= rest;
        }
        std::byte* fresh = block(kBlock);
        if (fresh == nullptr) return nullptr;
        lists_.next = fresh;
        lists_.left = kBlock;
    }
    std::byte* piece = lists_.next;
    lists_.next += whole;
    lists_.left -= whole;
    return piece;
}

void ScriptMemory::give(void* piece, std::size_t list) { lists_.free[list] = new (piece) Free{lists_.free[list]}; }

void* ScriptMemory::allocate(void* pool, void* old, std::size_t oldSize, std::size_t size) {
    ScriptMemory& m = *static_cast<ScriptMemory*>(pool);
    if (!m.pooled_) {
        if (size > 0) return std::realloc(old, size);
        std::free(old);
        return nullptr;
    }
    if (old == nullptr) oldSize = 0;  // Then Lua says here what kind of object it is for.
    if (size > std::size_t{1} << 40) return nullptr;
    const std::size_t was = oldSize > 0 ? listOf(oldSize) : 0, will = size > 0 ? listOf(size) : 0;
    if (size == 0) {
        if (oldSize > 0) m.give(old, was);
        return nullptr;
    }
    if (oldSize > 0 && was == will) return old;
    void* piece = m.take(will);
    if (piece == nullptr) return nullptr;
    if (oldSize > 0) {
        std::memcpy(piece, old, std::min(oldSize, size));
        m.give(old, was);
    }
    return piece;
}

bool ScriptMemory::keep(Image& out) const {
    if (!pooled_) return false;
    out.blocks = blocks_;
    out.lists = lists_;
    std::size_t size = 0;
    for (const Block& b : blocks_) size += b.size;
    out.bytes.resize(size);
    std::size_t at = 0;
    for (const Block& b : blocks_) {
        std::memcpy(out.bytes.data() + at, b.bytes.get(), b.size);
        at += b.size;
    }
    return true;
}

void ScriptMemory::putBack(const Image& image) {
    std::unordered_set<const std::byte*> known;
    for (const Block& b : image.blocks) known.insert(b.bytes.get());
    std::vector<Block> others;
    for (std::vector<Block>* list : {&blocks_, &spare_}) {
        for (Block& b : *list) if (known.count(b.bytes.get()) == 0) others.push_back(std::move(b));
    }
    spare_ = std::move(others);
    blocks_ = image.blocks;
    lists_ = image.lists;
    std::size_t at = 0;
    for (const Block& b : blocks_) {
        std::memcpy(b.bytes.get(), image.bytes.data() + at, b.size);
        at += b.size;
    }
}

}  // namespace orange
