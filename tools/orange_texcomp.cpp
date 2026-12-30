// Compresses an image into an .ogt file: a small header followed by BC4, BC5 or BC7 blocks for every mip.
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <string>

#include "engine/assets/TextureCodec.h"

using namespace orange;

namespace {

int fail(const std::string& message) {
    std::fprintf(stderr, "%s\n", message.c_str());
    return 1;
}

}  // namespace

int main(int argc, char** argv) {
    std::string input;
    std::string output;
    TextureKind kind = TextureKind::Color;
    int quality = 2;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--color") kind = TextureKind::Color;
        else if (a == "--linear") kind = TextureKind::Linear;
        else if (a == "--normal") kind = TextureKind::Normal;
        else if (a == "--mask") kind = TextureKind::Mask;
        else if (a == "--draft") quality = -1;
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
            "  --draft, --fast, --best  trade speed for quality\n", stderr);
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
    const EncodedTexture result = encodeTexture(pixels, static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), kind, quality, true, true);
    stbi_image_free(pixels);
    const OgtHeader& header = result.header;

    std::ofstream out(output, std::ios::binary);
    out.write(reinterpret_cast<const char*>(&header), sizeof(header));
    out.write(reinterpret_cast<const char*>(result.data.data()), static_cast<std::streamsize>(result.data.size()));
    if (!out.flush()) return fail("Cannot write " + output);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::printf("%s: %dx%d, %u mips, BC%u, %.1f KB (%.1fx smaller), %.1f dB, %.2f s\n", output.c_str(), width, height, header.mipCount, header.format, static_cast<double>(result.data.size()) / 1024.0,
                static_cast<double>(width) * height * 4 * 4 / 3 / static_cast<double>(result.data.size()), result.psnr, seconds);
    return 0;
}
