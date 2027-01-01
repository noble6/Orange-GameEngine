#include "engine/assets/GltfCompression.h"

#include <cgltf.h>
#include <draco/compression/decode.h>
#include <meshoptimizer.h>

#include <algorithm>
#include <cstring>

namespace orange {
namespace {

std::string unpackView(cgltf_buffer_view& view, GltfUnpacked& out) {
    const cgltf_meshopt_compression& c = view.meshopt_compression;
    if (c.buffer == nullptr || c.buffer->data == nullptr || c.offset > c.buffer->size || c.size > c.buffer->size - c.offset) return "compressed data is missing";
    const bool vertices = c.mode == cgltf_meshopt_compression_mode_attributes;
    // What the decoder asks for. Anything else would be a programming error there.
    if (vertices ? c.stride == 0 || c.stride > 256 || c.stride % 4 != 0 : c.stride != 2 && c.stride != 4) return "compressed data has an odd layout";
    if (c.mode == cgltf_meshopt_compression_mode_triangles && c.count % 3 != 0) return "compressed triangles are incomplete";
    if (c.count > (std::size_t{1} << 31) / c.stride || c.count * c.stride > view.size) return "compressed data does not fit";
    std::vector<std::uint8_t>& to = out.blocks.emplace_back(std::max(view.size, std::size_t{1}));
    const unsigned char* from = static_cast<const unsigned char*>(c.buffer->data) + c.offset;
    int result = -1;
    if (vertices) result = meshopt_decodeVertexBuffer(to.data(), c.count, c.stride, from, c.size);
    else if (c.mode == cgltf_meshopt_compression_mode_triangles) result = meshopt_decodeIndexBuffer(to.data(), c.count, c.stride, from, c.size);
    else if (c.mode == cgltf_meshopt_compression_mode_indices) result = meshopt_decodeIndexSequence(to.data(), c.count, c.stride, from, c.size);
    if (result != 0) return "compressed data is damaged";
    if (c.filter == cgltf_meshopt_compression_filter_octahedral && (c.stride == 4 || c.stride == 8)) meshopt_decodeFilterOct(to.data(), c.count, c.stride);
    if (c.filter == cgltf_meshopt_compression_filter_quaternion && c.stride == 8) meshopt_decodeFilterQuat(to.data(), c.count, c.stride);
    if (c.filter == cgltf_meshopt_compression_filter_exponential) meshopt_decodeFilterExp(to.data(), c.count, c.stride);
    view.data = to.data();
    out.borrowed.push_back(&view);
    return {};
}

// Numbers that fill an accessor, one element after the other.
template <class T>
T* fill(cgltf_accessor& a, std::size_t count, std::size_t components, cgltf_component_type type, GltfUnpacked& out) {
    std::vector<std::uint8_t>& block = out.blocks.emplace_back(std::max(count * components * sizeof(T), std::size_t{1}));
    cgltf_buffer_view& view = *out.views.emplace_back(std::make_unique<cgltf_buffer_view>());
    view.data = block.data();
    view.size = block.size();
    a.buffer_view = &view;
    a.component_type = type;
    a.count = count;
    a.offset = 0;
    a.stride = components * sizeof(T);
    a.normalized = 0;
    a.is_sparse = 0;
    return reinterpret_cast<T*>(block.data());
}

std::string unpackPrimitive(cgltf_data& file, cgltf_primitive& prim, GltfUnpacked& out) {
    const cgltf_draco_mesh_compression& c = prim.draco_mesh_compression;
    const std::uint8_t* data = c.buffer_view != nullptr ? cgltf_buffer_view_data(c.buffer_view) : nullptr;
    if (data == nullptr || prim.type != cgltf_primitive_type_triangles) return "compressed data is missing";
    draco::DecoderBuffer buffer;
    buffer.Init(reinterpret_cast<const char*>(data), c.buffer_view->size);
    draco::Decoder decoder;
    auto decoded = decoder.DecodeMeshFromBuffer(&buffer);
    if (!decoded.ok()) return decoded.status().error_msg_string();
    const draco::Mesh& mesh = *decoded.value();
    const std::size_t points = mesh.num_points();
    for (std::size_t i = 0; i < c.attributes_count; ++i) {
        // The parser takes the id for the number of an accessor.
        const auto id = static_cast<std::uint32_t>(c.attributes[i].data - file.accessors);
        const draco::PointAttribute* from = mesh.GetAttributeByUniqueId(id);
        cgltf_accessor* to = nullptr;
        for (std::size_t k = 0; k < prim.attributes_count; ++k) {
            if (std::strcmp(prim.attributes[k].name, c.attributes[i].name) == 0) to = prim.attributes[k].data;
        }
        if (to == nullptr) continue;
        const std::size_t components = cgltf_num_components(to->type);
        if (from == nullptr || to->count != points || components > 4) return "a compressed attribute does not fit";
        const bool whole = c.attributes[i].type == cgltf_attribute_type_joints;
        float* numbers = whole ? nullptr : fill<float>(*to, points, components, cgltf_component_type_r_32f, out);
        std::uint32_t* ids = whole ? fill<std::uint32_t>(*to, points, components, cgltf_component_type_r_32u, out) : nullptr;
        for (std::size_t p = 0; p < points; ++p) {
            const draco::AttributeValueIndex at = from->mapped_index(draco::PointIndex(static_cast<std::uint32_t>(p)));
            const auto wanted = static_cast<std::int8_t>(components);
            if (at.value() >= from->size()) return "a compressed attribute is damaged";
            const bool good = whole ? from->ConvertValue<std::uint32_t>(at, wanted, ids + p * components) : from->ConvertValue<float>(at, wanted, numbers + p * components);
            if (!good) return "a compressed attribute is damaged";
        }
    }
    if (prim.indices == nullptr) return "compressed triangles are missing";
    std::uint32_t* index = fill<std::uint32_t>(*prim.indices, mesh.num_faces() * std::size_t{3}, 1, cgltf_component_type_r_32u, out);
    for (std::uint32_t f = 0; f < mesh.num_faces(); ++f) {
        const draco::Mesh::Face& face = mesh.face(draco::FaceIndex(f));
        for (std::size_t k = 0; k < 3; ++k) *index++ = face[k].value();
    }
    return {};
}

}  // namespace

GltfUnpacked::~GltfUnpacked() {
    for (cgltf_buffer_view* view : borrowed) view->data = nullptr;
}

std::string unpackGltf(cgltf_data& file, GltfUnpacked& out) {
    for (std::size_t i = 0; i < file.buffer_views_count; ++i) {
        cgltf_buffer_view& view = file.buffer_views[i];
        if (!view.has_meshopt_compression) continue;
        if (std::string error = unpackView(view, out); !error.empty()) return error;
    }
    for (std::size_t i = 0; i < file.meshes_count; ++i) {
        for (std::size_t p = 0; p < file.meshes[i].primitives_count; ++p) {
            cgltf_primitive& prim = file.meshes[i].primitives[p];
            if (!prim.has_draco_mesh_compression) continue;
            if (std::string error = unpackPrimitive(file, prim, out); !error.empty()) return std::string("mesh ") + (file.meshes[i].name != nullptr ? file.meshes[i].name : std::to_string(i).c_str()) + ", " + error;
        }
    }
    return {};
}

}  // namespace orange
