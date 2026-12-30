#pragma once

#include <cstddef>
#include <functional>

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
    static int workers();
};

}  // namespace orange
