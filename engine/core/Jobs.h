#pragma once

#include <cstddef>
#include <functional>

namespace orange {

// Worker threads for things that may finish later. The simulation never uses them, as it has to be repeatable.
class Jobs {
public:
    static void run(std::function<void()> job);
    // Calls body(0) to body(count - 1) on all threads and returns when every one is done. Also fine inside a job.
    static void parallel(std::size_t count, const std::function<void(std::size_t)>& body);
    static int workers();
};

}  // namespace orange
