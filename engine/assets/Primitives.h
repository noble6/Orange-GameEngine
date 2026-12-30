#pragma once

#include <string>
#include <vector>

#include "engine/assets/AssetLibrary.h"

namespace orange {

bool generatePrimitive(const std::string& name, std::vector<SourceVertex>& vertices, std::vector<std::uint32_t>& indices);
bool generateTexture(const std::string& name, TextureAsset& texture);

}  // namespace orange
