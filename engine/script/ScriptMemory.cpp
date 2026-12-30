#include "engine/script/ScriptMemory.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <new>

namespace orange {
namespace {

// The address sanitizer only sees mistakes in memory that it hands out itself.
#if defined(__SANITIZE_ADDRESS__)
constexpr bool kPooled = false;
#else
constexpr bool kPooled = true;
#endif

}  // namespace

void* ScriptMemory::take(std::size_t size) {
    const std::size_t list = (size - 1) / kStep;
    if (Free* f = free_[list]; f != nullptr) {
        free_[list] = f->next;
        return f;
    }
    const std::size_t whole = (list + 1) * kStep;
    if (left_ < whole) {
        while (left_ >= kStep) {  // What is left of the block is still good for something small.
            const std::size_t rest = std::min(left_, kLargest);
            give(next_, rest);
            next_ += rest;
            left_ -= rest;
        }
        std::unique_ptr<std::byte[]> block(new (std::nothrow) std::byte[kBlock]);
        if (block == nullptr) return nullptr;
        next_ = block.get();
        left_ = kBlock;
        blocks_.push_back(std::move(block));
    }
    std::byte* piece = next_;
    next_ += whole;
    left_ -= whole;
    return piece;
}

void ScriptMemory::give(void* piece, std::size_t size) {
    const std::size_t list = (size - 1) / kStep;
    free_[list] = new (piece) Free{free_[list]};
}

void* ScriptMemory::allocate(void* pool, void* old, std::size_t oldSize, std::size_t size) {
    ScriptMemory& m = *static_cast<ScriptMemory*>(pool);
    if (old == nullptr) oldSize = 0;  // Then Lua says here what kind of object it is for.
    const bool was = kPooled && oldSize > 0 && oldSize <= kLargest;
    const bool will = kPooled && size > 0 && size <= kLargest;
    if (!was && !will) {
        if (size > 0) return std::realloc(old, size);
        std::free(old);
        return nullptr;
    }
    if (size == 0) {
        m.give(old, oldSize);
        return nullptr;
    }
    if (was && will && (oldSize - 1) / kStep == (size - 1) / kStep) return old;
    void* piece = will ? m.take(size) : std::malloc(size);
    if (piece == nullptr) return nullptr;
    if (old != nullptr) {
        std::memcpy(piece, old, std::min(oldSize, size));
        if (was) m.give(old, oldSize);
        else std::free(old);
    }
    return piece;
}

}  // namespace orange
