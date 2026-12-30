#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace orange {

// Worker threads. The simulation has to be repeatable, so it only gives them loops whose passes know nothing of each other.
class Jobs {
public:
    static void run(std::function<void()> job);
    // Calls body(0) to body(count - 1) on all threads and returns when every one is done. Also fine inside a job.
    static void parallel(std::size_t count, const std::function<void(std::size_t)>& body);
    // The same in pieces of a few, for short bodies. On this thread alone if there are too few to be worth waking others.
    template <class F>
    static void inPieces(std::size_t count, std::size_t piece, const F& body) {
        const std::size_t pieces = (count + piece - 1) / piece;
        const auto part = [&](std::size_t p) {
            for (std::size_t i = p * piece; i < count && i < (p + 1) * piece; ++i) body(i);
        };
        if (pieces <= 2) {
            for (std::size_t p = 0; p < pieces; ++p) part(p);
        } else {
            parallel(pieces, part);
        }
    }
    // Work in stages: a stage begins when every block of the one before is done. blocks[s] is how many stage s has.
    // Threads stay awake in between, so this is for many short stages, a few milliseconds in all.
    // Nobody waits for a thread that is late: whoever is there does the work.
    static void stages(const std::vector<std::uint32_t>& blocks, const std::function<void(std::uint32_t stage, std::uint32_t block)>& body);
    static int workers();
};

}  // namespace orange
