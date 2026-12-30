#include "engine/assets/TextureCodec.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <mutex>

#include "bc7decomp.h"
#include "bc7enc.h"
#include "engine/core/Jobs.h"
#include "rgbcx.h"

namespace orange {
namespace {

struct Image {
    int width = 0;
    int height = 0;
    std::vector<float> texels;  // Linear light, or unit vectors for normal maps.
};

float toLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
float toSrgb(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f; }
std::uint8_t quantize(float v) { return static_cast<std::uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); }

Image decode(const std::uint8_t* rgba, std::uint32_t w, std::uint32_t h, TextureKind kind) {
    std::array<float, 256> value{};
    for (std::size_t i = 0; i < 256; ++i) {
        const float v = static_cast<float>(i) / 255.0f;
        value[i] = kind == TextureKind::Color ? toLinear(v) : (kind == TextureKind::Normal ? v * 2 - 1 : v);
    }
    Image out;
    out.width = static_cast<int>(w);
    out.height = static_cast<int>(h);
    const std::size_t row = static_cast<std::size_t>(w) * 4;
    out.texels.resize(row * h);
    Jobs::parallel(h, [&](std::size_t y) {
        for (std::size_t i = y * row; i < (y + 1) * row; ++i) out.texels[i] = i % 4 == 3 ? static_cast<float>(rgba[i]) / 255.0f : value[rgba[i]];
    });
    return out;
}

// Averages exactly the area each smaller texel covers, so odd sizes do not shift.
Image halve(const Image& in, TextureKind kind) {
    Image out;
    out.width = std::max(1, in.width / 2);
    out.height = std::max(1, in.height / 2);
    out.texels.resize(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height) * 4);
    const float sx = static_cast<float>(in.width) / static_cast<float>(out.width);
    const float sy = static_cast<float>(in.height) / static_cast<float>(out.height);
    Jobs::parallel(static_cast<std::size_t>(out.height), [&](std::size_t line) {
        const int y = static_cast<int>(line);
        for (int x = 0; x < out.width; ++x) {
            float sum[4] = {};
            float total = 0;
            const float x0 = static_cast<float>(x) * sx;
            const float y0 = static_cast<float>(y) * sy;
            for (int v = static_cast<int>(y0); v < in.height && static_cast<float>(v) < y0 + sy; ++v) {
                const float wy = std::min(static_cast<float>(v + 1), y0 + sy) - std::max(static_cast<float>(v), y0);
                for (int u = static_cast<int>(x0); u < in.width && static_cast<float>(u) < x0 + sx; ++u) {
                    const float w = wy * (std::min(static_cast<float>(u + 1), x0 + sx) - std::max(static_cast<float>(u), x0));
                    const float* t = &in.texels[(static_cast<std::size_t>(v) * static_cast<std::size_t>(in.width) + static_cast<std::size_t>(u)) * 4];
                    for (int c = 0; c < 4; ++c) sum[c] += t[c] * w;
                    total += w;
                }
            }
            for (float& c : sum) c /= std::max(total, 1e-6f);
            if (kind == TextureKind::Normal) {
                const float n = std::sqrt(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]);
                for (int c = 0; c < 3; ++c) sum[c] = n > 1e-6f ? sum[c] / n : (c == 2 ? 1.0f : 0.0f);
            }
            std::copy(sum, sum + 4, &out.texels[(line * static_cast<std::size_t>(out.width) + static_cast<std::size_t>(x)) * 4]);
        }
    });
    return out;
}

void texel(const Image& in, int x, int y, TextureKind kind, std::uint8_t* out) {
    const float* t = &in.texels[(static_cast<std::size_t>(y) * static_cast<std::size_t>(in.width) + static_cast<std::size_t>(x)) * 4];
    for (int c = 0; c < 3; ++c) out[c] = quantize(kind == TextureKind::Color ? toSrgb(t[c]) : (kind == TextureKind::Normal ? t[c] * 0.5f + 0.5f : t[c]));
    out[3] = quantize(t[3]);
}

void appendRaw(const Image& level, TextureKind kind, std::vector<std::uint8_t>& data) {
    const std::size_t base = data.size();
    const std::size_t row = static_cast<std::size_t>(level.width) * 4;
    data.resize(base + row * static_cast<std::size_t>(level.height));
    Jobs::parallel(static_cast<std::size_t>(level.height), [&](std::size_t y) {
        for (int x = 0; x < level.width; ++x) texel(level, x, static_cast<int>(y), kind, &data[base + y * row + static_cast<std::size_t>(x) * 4]);
    });
}

}  // namespace

std::uint64_t mipBytes(const OgtHeader& h, std::uint32_t mip) {
    const std::uint64_t w = std::max(1u, h.width >> mip);
    const std::uint64_t t = std::max(1u, h.height >> mip);
    if (h.format == 0) return w * t * 4;
    return (w + 3) / 4 * ((t + 3) / 4) * (h.format == 4 ? 8 : 16);
}

std::uint64_t mipOffset(const OgtHeader& h, std::uint32_t mip) {
    std::uint64_t sum = 0;
    for (std::uint32_t i = 0; i < mip; ++i) sum += mipBytes(h, i);
    return sum;
}

bool validHeader(const OgtHeader& h) {
    return std::memcmp(h.magic, "OGT1", 4) == 0 && h.width > 0 && h.height > 0 && h.width <= 16384 && h.height <= 16384 && h.mipCount > 0 && h.mipCount <= 15 &&
           (h.format == 0 || h.format == 4 || h.format == 5 || h.format == 7) && (std::max(h.width, h.height) >> (h.mipCount - 1)) > 0;
}

EncodedTexture encodeTexture(const std::uint8_t* rgba, std::uint32_t width, std::uint32_t height, TextureKind kind, int quality, bool compress, bool measure) {
    static std::once_flag once;
    std::call_once(once, [] {
        bc7enc_compress_block_init();
        rgbcx::init();
    });
    bc7enc_compress_block_params params;
    bc7enc_compress_block_params_init(&params);
    if (kind != TextureKind::Color) bc7enc_compress_block_params_init_linear_weights(&params);
    params.m_uber_level = static_cast<std::uint32_t>(std::max(quality, 0));
    if (quality < 0) params.m_mode_mask = 1u << 6;

    EncodedTexture out;
    OgtHeader& h = out.header;
    h.width = width;
    h.height = height;
    h.format = !compress ? 0 : (kind == TextureKind::Mask ? 4 : (kind == TextureKind::Normal ? 5 : 7));
    for (std::uint32_t s = std::max(width, height); s > 0; s /= 2) ++h.mipCount;
    out.data.reserve(mipOffset(h, h.mipCount));
    const std::size_t blockSize = h.format == 4 ? 8 : 16;
    const int used = h.format == 4 ? 1 : (h.format == 5 ? 2 : 4);

    Image level = decode(rgba, width, height, kind);
    for (std::uint32_t mip = 0; mip < h.mipCount; ++mip) {
        if (mip > 0) level = halve(level, kind);
        if (h.format == 0) {
            appendRaw(level, kind, out.data);
            continue;
        }
        const int bx = (level.width + 3) / 4;
        const int by = (level.height + 3) / 4;
        const std::size_t base = out.data.size();
        out.data.resize(base + static_cast<std::size_t>(bx) * static_cast<std::size_t>(by) * blockSize);
        std::vector<double> rowError(static_cast<std::size_t>(by), 0.0);
        Jobs::parallel(static_cast<std::size_t>(by), [&](std::size_t row) {
            for (int col = 0; col < bx; ++col) {
                std::uint8_t block[64];
                for (int i = 0; i < 16; ++i) {
                    const int x = std::min(col * 4 + i % 4, level.width - 1);
                    const int y = std::min(static_cast<int>(row) * 4 + i / 4, level.height - 1);
                    if (mip == 0) std::memcpy(block + i * 4, rgba + (static_cast<std::size_t>(y) * width + static_cast<std::size_t>(x)) * 4, 4);
                    else texel(level, x, y, kind, block + i * 4);
                }
                std::uint8_t* dst = &out.data[base + (row * static_cast<std::size_t>(bx) + static_cast<std::size_t>(col)) * blockSize];
                if (h.format == 4) rgbcx::encode_bc4(dst, block);
                else if (h.format == 5) rgbcx::encode_bc5(dst, block);
                else bc7enc_compress_block(dst, block, &params);
                if (!measure || mip > 0) continue;
                std::uint8_t back[64] = {};
                if (h.format == 4) rgbcx::unpack_bc4(dst, back);
                else if (h.format == 5) rgbcx::unpack_bc5(dst, back);
                else bc7decomp::unpack_bc7(dst, reinterpret_cast<bc7decomp::color_rgba*>(back));
                for (int i = 0; i < 16; ++i) {
                    for (int c = 0; c < used; ++c) {
                        const double d = static_cast<double>(block[i * 4 + c]) - back[i * 4 + c];
                        rowError[row] += d * d;
                    }
                }
            }
        });
        if (measure && mip == 0) {
            double sum = 0;
            for (const double e : rowError) sum += e;
            const double mse = sum / (static_cast<double>(bx) * by * 16 * used);
            out.psnr = mse > 0 ? 10 * std::log10(255.0 * 255.0 / mse) : 99;
        }
    }
    return out;
}

EncodedTexture shrinkTexture(const std::uint8_t* rgba, std::uint32_t width, std::uint32_t height, TextureKind kind, std::uint32_t longest) {
    Image level = decode(rgba, width, height, kind);
    while (static_cast<std::uint32_t>(std::max(level.width, level.height)) > longest) level = halve(level, kind);
    EncodedTexture out;
    out.header.width = static_cast<std::uint32_t>(level.width);
    out.header.height = static_cast<std::uint32_t>(level.height);
    out.header.mipCount = 1;
    out.header.format = 0;
    appendRaw(level, kind, out.data);
    return out;
}

}  // namespace orange
