#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct cgltf_data;
struct cgltf_buffer_view;

namespace orange {

// Unpacked data of a glTF file. Has to live as long as the file is read, and go before it.
struct GltfUnpacked {
    GltfUnpacked() = default;
    GltfUnpacked(const GltfUnpacked&) = delete;
    GltfUnpacked& operator=(const GltfUnpacked&) = delete;
    ~GltfUnpacked();
    std::vector<std::vector<std::uint8_t>> blocks;
    std::vector<std::unique_ptr<cgltf_buffer_view>> views;
    std::vector<cgltf_buffer_view*> borrowed;  // Of the file. It must not free what is ours.
};

// Unpacks meshes that were compressed with Draco or meshoptimizer, so that everything can be read as if they had not
// been. Returns what went wrong, or nothing.
std::string unpackGltf(cgltf_data& file, GltfUnpacked& out);

}  // namespace orange
