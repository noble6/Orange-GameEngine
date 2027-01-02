#pragma once

#include <filesystem>
#include <system_error>

namespace orange {

// Puts a finished file in the place of an older one, in one step, so that nobody ever sees half of it. On Windows this
// fails while anybody else has the old one open, such as a virus scanner for a moment, so there it is tried for a while.
void replaceFile(const std::filesystem::path& finished, const std::filesystem::path& old, std::error_code& ec);

}  // namespace orange
