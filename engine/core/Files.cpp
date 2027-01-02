#include "engine/core/Files.h"

#include <chrono>
#include <thread>

namespace orange {

void replaceFile(const std::filesystem::path& finished, const std::filesystem::path& old, std::error_code& ec) {
    std::filesystem::rename(finished, old, ec);
#ifdef _WIN32
    for (int i = 0; i < 40 && ec == std::errc::permission_denied; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        std::filesystem::rename(finished, old, ec);
    }
#endif
}

}  // namespace orange
