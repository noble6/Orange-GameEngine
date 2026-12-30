// Compresses an image into an .ogt file: a small header followed by BC4, BC5 or BC7 blocks for every mip.
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "bc7decomp.h"
#include "bc7enc.h"
#include "rgbcx.h"

namespace {

struct OgtHeader {
    char magic[4] = {'O', 'G', 'T', '1'};
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t mipCount = 0;
    std::uint32_t format = 7;  // 4 = BC4 (one channel), 5 = BC5 (normals), 7 = BC7 (color, masks)
};
static_assert(sizeof(OgtHeader) == 20);

enum class Kind { Color, Linear, Normal, Mask };

struct Image {
    int width = 0;
    int height = 0;
    std::vector<float> texels;  // Linear light, or unit vectors for normal maps.
};

float toLinear(float c) {
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

float toSrgb(float c) {
    return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}

// Averages exactly the area each smaller texel covers, so odd sizes do not shift.
Image halve(const Image& in, Kind kind) {
    Image out;
    out.width = std::max(1, in.width / 2);
    out.height = std::max(1, in.height / 2);
    out.texels.resize(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height) * 4);
    const float sx = static_cast<float>(in.width) / static_cast<float>(out.width);
    const float sy = static_cast<float>(in.height) / static_cast<float>(out.height);
    for (int y = 0; y < out.height; ++y) {
        for (int x = 0; x < out.width; ++x) {
            float sum[4] = {};
            float total = 0;
            const float x0 = static_cast<float>(x) * sx;
            const float y0 = static_cast<float>(y) * sy;
            for (int v = static_cast<int>(y0); v < in.height && static_cast<float>(v) < y0 + sy; ++v) {
                const float wy = std::min(static_cast<float>(v + 1), y0 + sy) - std::max(static_cast<float>(v), y0);
                for (int u = static_cast<int>(x0); u < in.width && static_cast<float>(u) < x0 + sx; ++u) {
                    const float w = wy * (std::min(static_cast<float>(u + 1), x0 + sx) - std::max(static_cast<float>(u), x0));
                    const float* t = &in.texels[static_cast<std::size_t>(v * in.width + u) * 4];
                    for (int c = 0; c < 4; ++c) sum[c] += t[c] * w;
                    total += w;
                }
            }
            for (float& c : sum) c /= std::max(total, 1e-6f);
            if (kind == Kind::Normal) {
                const float n = std::sqrt(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]);
                for (int c = 0; c < 3; ++c) sum[c] = n > 1e-6f ? sum[c] / n : (c == 2 ? 1.0f : 0.0f);
            }
            std::copy(sum, sum + 4, &out.texels[static_cast<std::size_t>(y * out.width + x) * 4]);
        }
    }
    return out;
}

std::uint8_t quantize(float v) {
    return static_cast<std::uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
}

int fail(const std::string& message) {
    std::fprintf(stderr, "%s\n", message.c_str());
    return 1;
}

}  // namespace

int main(int argc, char** argv) {
    std::string input;
    std::string output;
    Kind kind = Kind::Color;
    int quality = 2;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--color") kind = Kind::Color;
        else if (a == "--linear") kind = Kind::Linear;
        else if (a == "--normal") kind = Kind::Normal;
        else if (a == "--mask") kind = Kind::Mask;
        else if (a == "--fast") quality = 0;
        else if (a == "--best") quality = 4;
        else if (a[0] == '-' || !output.empty()) input.clear(), i = argc;
        else (input.empty() ? input : output) = a;
    }
    if (input.empty()) {
        std::fputs(
            "Usage: orange_texcomp <image> [output.ogt] [options]\n"
            "  --color   BC7, color stored as sRGB (default)\n"
            "  --linear  BC7, plain data such as occlusion, roughness and metallic\n"
            "  --normal  BC5, tangent space normal map\n"
            "  --mask    BC4, red channel only\n"
            "  --fast, --best  trade speed for quality\n", stderr);
        return 1;
    }
    if (output.empty()) output = input.substr(0, input.find_last_of('.')) + ".ogt";

    int width = 0;
    int height = 0;
    int channels = 0;
    stbi_uc* pixels = stbi_load(input.c_str(), &width, &height, &channels, 4);
    if (pixels == nullptr) return fail("Cannot load " + input + ": " + stbi_failure_reason());
    if (width > 16384 || height > 16384) return fail("Images over 16384 pixels are not supported");

    const auto start = std::chrono::steady_clock::now();
    Image level;
    level.width = width;
    level.height = height;
    level.texels.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);
    for (std::size_t i = 0; i < level.texels.size(); ++i) {
        const float v = static_cast<float>(pixels[i]) / 255.0f;
        level.texels[i] = i % 4 == 3 ? v : (kind == Kind::Color ? toLinear(v) : (kind == Kind::Normal ? v * 2 - 1 : v));
    }
    stbi_image_free(pixels);

    OgtHeader header;
    header.width = static_cast<std::uint32_t>(width);
    header.height = static_cast<std::uint32_t>(height);
    header.format = kind == Kind::Mask ? 4 : (kind == Kind::Normal ? 5 : 7);
    for (int s = std::max(width, height); s > 0; s /= 2) ++header.mipCount;

    bc7enc_compress_block_init();
    rgbcx::init();
    bc7enc_compress_block_params params;
    bc7enc_compress_block_params_init(&params);
    if (kind != Kind::Color) bc7enc_compress_block_params_init_linear_weights(&params);
    params.m_uber_level = static_cast<std::uint32_t>(quality);

    const std::size_t blockSize = header.format == 4 ? 8 : 16;
    const int used = header.format == 4 ? 1 : (header.format == 5 ? 2 : 4);
    std::vector<std::uint8_t> file;
    double psnr = 0;
    for (std::uint32_t mip = 0; mip < header.mipCount; ++mip) {
        if (mip > 0) level = halve(level, kind);
        const int bx = (level.width + 3) / 4;
        const int by = (level.height + 3) / 4;
        const std::size_t base = file.size();
        file.resize(base + static_cast<std::size_t>(bx) * static_cast<std::size_t>(by) * blockSize);
        std::vector<double> rowError(static_cast<std::size_t>(by), 0.0);
        std::atomic<int> next{0};
        const auto work = [&] {
            for (int row = next++; row < by; row = next++) {
                for (int col = 0; col < bx; ++col) {
                    std::uint8_t block[64];
                    for (int i = 0; i < 16; ++i) {
                        const int x = std::min(col * 4 + i % 4, level.width - 1);
                        const int y = std::min(row * 4 + i / 4, level.height - 1);
                        const float* t = &level.texels[static_cast<std::size_t>(y * level.width + x) * 4];
                        for (int c = 0; c < 4; ++c) block[i * 4 + c] = quantize(c == 3 ? t[c] : (kind == Kind::Color ? toSrgb(t[c]) : (kind == Kind::Normal ? t[c] * 0.5f + 0.5f : t[c])));
                    }
                    std::uint8_t* dst = &file[base + static_cast<std::size_t>(row * bx + col) * blockSize];
                    std::uint8_t back[64] = {};
                    if (header.format == 4) {
                        rgbcx::encode_bc4(dst, block);
                        rgbcx::unpack_bc4(dst, back);
                    } else if (header.format == 5) {
                        rgbcx::encode_bc5(dst, block);
                        rgbcx::unpack_bc5(dst, back);
                    } else {
                        bc7enc_compress_block(dst, block, &params);
                        bc7decomp::unpack_bc7(dst, reinterpret_cast<bc7decomp::color_rgba*>(back));
                    }
                    for (int i = 0; i < 16; ++i) {
                        for (int c = 0; c < used; ++c) {
                            const double d = static_cast<double>(block[i * 4 + c]) - back[i * 4 + c];
                            rowError[static_cast<std::size_t>(row)] += d * d;
                        }
                    }
                }
            }
        };
        std::vector<std::thread> threads;
        const int count = std::min(by, static_cast<int>(std::max(1u, std::thread::hardware_concurrency())));
        for (int i = 1; i < count; ++i) threads.emplace_back(work);
        work();
        for (std::thread& t : threads) t.join();
        if (mip == 0) {
            double sum = 0;
            for (const double e : rowError) sum += e;
            const double mse = sum / (static_cast<double>(bx) * by * 16 * used);
            psnr = mse > 0 ? 10 * std::log10(255.0 * 255.0 / mse) : 99;
        }
    }

    std::ofstream out(output, std::ios::binary);
    out.write(reinterpret_cast<const char*>(&header), sizeof(header));
    out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
    if (!out.flush()) return fail("Cannot write " + output);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::printf("%s: %dx%d, %u mips, BC%u, %.1f KB (%.1fx smaller), %.1f dB, %.2f s\n", output.c_str(), width, height, header.mipCount, header.format, static_cast<double>(file.size()) / 1024.0,
                static_cast<double>(width) * height * 4 * 4 / 3 / static_cast<double>(file.size()), psnr, seconds);
    return 0;
}
