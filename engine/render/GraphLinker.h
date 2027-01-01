#pragma once
// Turns the program of a material into a shader without a shader compiler. The template is a shader that was compiled
// with the engine and holds one function for every kind of step. All that is left to do is to write the function that
// calls them in order.

#include <cstdint>
#include <vector>

#include "engine/assets/MaterialGraph.h"

namespace orange {

// Empty if the template is not one.
std::vector<std::uint32_t> linkGraph(const std::vector<std::uint32_t>& shader, const std::vector<MaterialProgram::Word>& code);

}  // namespace orange
