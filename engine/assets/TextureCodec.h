#pragma once

#include <cstdint>
#include <vector>

namespace orange {

// The .ogt file: this header, then every mip from the largest to a single texel.
struct OgtHeader {
    char magic[4] = {'O', 'G', 'T', '1'};
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t mipCount = 0;
    std::uint32_t format = 7;  // 0 = RGBA8, 4 = BC4 (one channel), 5 = BC5 (normals), 7 = BC7 (color, masks)
};
static_assert(sizeof(OgtHeader) == 20);

enum class TextureKind { Color, Linear, Normal, Mask };

struct EncodedTexture {
    OgtHeader header;
    std::vector<std::uint8_t> data;
    double psnr = 0;  // Of the largest mip, if it was asked for.
};

std::uint64_t mipBytes(const OgtHeader& header, std::uint32_t mip);
std::uint64_t mipOffset(const OgtHeader& header, std::uint32_t mip);  // From the start of the data.
bool validHeader(const OgtHeader& header);

// Quality 0 to 4. Below 0 is made for waiting: a fraction of the time, a little less exact.
EncodedTexture encodeTexture(const std::uint8_t* rgba, std::uint32_t width, std::uint32_t height, TextureKind kind, int quality, bool compress = true, bool measure = false);
// A smaller RGBA8 picture whose longer side is at most this long.
EncodedTexture shrinkTexture(const std::uint8_t* rgba, std::uint32_t width, std::uint32_t height, TextureKind kind, std::uint32_t longest);

}  // namespace orange
