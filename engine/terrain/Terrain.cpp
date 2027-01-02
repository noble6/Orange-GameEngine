#include "engine/terrain/Terrain.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <random>

#include "engine/assets/AssetLibrary.h"
#include "engine/core/Files.h"
#include "engine/core/Calc.h"

namespace orange {
namespace {

constexpr char kMagic[4] = {'O', 'T', 'R', '1'};
constexpr int kTerrainLods = 5;

float hash(int x, int z, std::uint32_t seed) {
    std::uint32_t h = static_cast<std::uint32_t>(x) * 374761393u + static_cast<std::uint32_t>(z) * 668265263u + seed * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return static_cast<float>((h ^ (h >> 16)) & 0xFFFFFFu) / 8388607.5f - 1;
}

// Smooth noise from -1 to 1 with continuous slopes.
float noise(float x, float z, std::uint32_t seed) {
    const float fx = std::floor(x);
    const float fz = std::floor(z);
    const int ix = static_cast<int>(fx);
    const int iz = static_cast<int>(fz);
    const auto fade = [](float t) { return t * t * t * (t * (t * 6 - 15) + 10); };
    // Gradients instead of values: no visible grid.
    const auto corner = [&](int dx, int dz) {
        const float a = hash(ix + dx, iz + dz, seed) * 3.14159265f;
        return calc::cos(a) * (x - fx - static_cast<float>(dx)) + calc::sin(a) * (z - fz - static_cast<float>(dz));
    };
    const float u = fade(x - fx);
    const float v = fade(z - fz);
    return 1.5f * mathLerp(mathLerp(corner(0, 0), corner(1, 0), u), mathLerp(corner(0, 1), corner(1, 1), u), v);
}

float falloff(float distance, const TerrainBrush& b) {
    const float inner = b.radius * std::clamp(b.hardness, 0.0f, 0.99f);
    const float t = std::clamp((b.radius - distance) / (b.radius - inner), 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

// Moves a share of all weight to one layer.
std::uint32_t paint(std::uint32_t packed, int layer, float amount) {
    float w[4];
    float sum = 0;
    for (int i = 0; i < 4; ++i) {
        w[i] = static_cast<float>(packed >> (8 * i) & 255u) * (1 - amount) + (i == layer ? 255.0f * amount : 0.0f);
        sum += w[i];
    }
    int left = 255;
    int most = 0;
    std::uint32_t out = 0;
    int bytes[4];
    for (int i = 0; i < 4; ++i) {
        // Rounded towards the painted layer, so that a stroke always finishes.
        const float v = w[i] / std::max(sum, 1e-3f) * 255.0f;
        bytes[i] = i == layer ? static_cast<int>(std::ceil(v - 1e-3f)) : static_cast<int>(v);
        left -= bytes[i];
        if (bytes[i] > bytes[most]) most = i;
    }
    bytes[most] = std::clamp(bytes[most] + left, 0, 255);
    for (int i = 0; i < 4; ++i) out |= static_cast<std::uint32_t>(bytes[i]) << (8 * i);
    return out;
}

// Indices of a chunk, the same for all of them: every detail level, with walls that hang down along the borders to
// hide the gap to a neighbour with another level.
struct Grid {
    std::vector<std::uint32_t> indices;
    std::vector<MeshLod> lods;
};
constexpr int kRow = TerrainAsset::kChunk + 1;

const Grid& grid() {
    static const Grid g = [] {
        Grid out;
        const auto id = [](int x, int z) { return static_cast<std::uint32_t>(z * kRow + x); };
        const auto wall = [](int border, int i) { return static_cast<std::uint32_t>(kRow * kRow + border * kRow + i); };
        for (int l = 0; l < kTerrainLods; ++l) {
            const int s = 1 << l;
            MeshLod lod{static_cast<std::uint32_t>(out.indices.size()), 0, 0};
            const auto triangle = [&](std::uint32_t a, std::uint32_t b, std::uint32_t c) { out.indices.insert(out.indices.end(), {a, b, c}); };
            for (int z = 0; z < TerrainAsset::kChunk; z += s) {
                for (int x = 0; x < TerrainAsset::kChunk; x += s) {
                    triangle(id(x, z), id(x, z + s), id(x + s, z + s));
                    triangle(id(x, z), id(x + s, z + s), id(x + s, z));
                }
            }
            const int e = TerrainAsset::kChunk;
            for (int i = 0; i < e; i += s) {
                const auto strip = [&](int border, std::uint32_t a, std::uint32_t b) {  // Seen from outside a is on the left.
                    const std::uint32_t la = wall(border, border == 0 || border == 3 ? i + s : i);
                    const std::uint32_t lb = wall(border, border == 0 || border == 3 ? i : i + s);
                    triangle(a, la, lb);
                    triangle(a, lb, b);
                };
                strip(0, id(i + s, 0), id(i, 0));  // Towards -z.
                strip(1, id(i, e), id(i + s, e));  // +z
                strip(2, id(0, i), id(0, i + s));  // -x
                strip(3, id(e, i + s), id(e, i));  // +x
            }
            lod.indexCount = static_cast<std::uint32_t>(out.indices.size()) - lod.firstIndex;
            out.lods.push_back(lod);
        }
        return out;
    }();
    return g;
}

}  // namespace

void TerrainRect::add(const TerrainRect& r) {
    if (r.empty()) return;
    if (empty()) {
        *this = r;
        return;
    }
    x0 = std::min(x0, r.x0);
    z0 = std::min(z0, r.z0);
    x1 = std::max(x1, r.x1);
    z1 = std::max(z1, r.z1);
}

void TerrainAsset::create(int cellCount, float cellSize) {
    resize(std::clamp((cellCount + kChunk - 1) / kChunk, 1, kMaxCells / kChunk) * kChunk, std::clamp(cellSize, 0.1f, 100.0f));
    weights.assign(heights.size(), 255u);
}

bool TerrainAsset::read(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    char magic[4] = {};
    std::int32_t count = 0;
    float size = 0;
    in.read(magic, 4);
    in.read(reinterpret_cast<char*>(&count), 4);
    in.read(reinterpret_cast<char*>(&size), 4);
    if (!in || std::memcmp(magic, kMagic, 4) != 0 || count < kChunk || count > kMaxCells || count % kChunk != 0 || !(size >= 0.1f && size <= 100.0f)) return false;
    // A file that ends too early leaves everything as it was.
    const std::size_t points = static_cast<std::size_t>(count + 1) * static_cast<std::size_t>(count + 1);
    std::vector<float> newHeights(points);
    std::vector<std::uint32_t> newWeights(points);
    in.read(reinterpret_cast<char*>(newHeights.data()), static_cast<std::streamsize>(points * 4));
    in.read(reinterpret_cast<char*>(newWeights.data()), static_cast<std::streamsize>(points * 4));
    if (!in) return false;
    create(count, size);
    if (heights.size() != points || weights.size() != points) return false;
    heights = std::move(newHeights);
    weights = std::move(newWeights);
    for (float& h : heights) h = std::isfinite(h) ? std::clamp(h, -10000.0f, 10000.0f) : 0.0f;
    updateBlocks(0, 0, cells, cells);
    return true;
}

bool TerrainAsset::write(const std::filesystem::path& file) const {
    const std::filesystem::path temp = file.string() + ".tmp";
    {
        std::ofstream out(temp, std::ios::binary);
        const std::int32_t count = cells;
        out.write(kMagic, 4);
        out.write(reinterpret_cast<const char*>(&count), 4);
        out.write(reinterpret_cast<const char*>(&cell), 4);
        out.write(reinterpret_cast<const char*>(heights.data()), static_cast<std::streamsize>(heights.size() * 4));
        out.write(reinterpret_cast<const char*>(weights.data()), static_cast<std::streamsize>(weights.size() * 4));
        if (!out.flush()) return false;
    }
    std::error_code ec;
    replaceFile(temp, file, ec);
    return !ec;
}

Vec3 TerrainAsset::chunkOrigin(int chunk) const {
    const float half = size() * 0.5f;
    return Vec3{static_cast<float>(chunk % chunkSide() * kChunk) * cell - half, 0, static_cast<float>(chunk / chunkSide() * kChunk) * cell - half};
}

void TerrainAsset::buildChunk(int chunk, MeshAsset& out) const {
    const int cx = chunk % chunkSide() * kChunk;
    const int cz = chunk / chunkSide() * kChunk;
    std::vector<SourceVertex> v(static_cast<std::size_t>(kRow * kRow + 4 * kRow));
    Vec2 range{1e30f, -1e30f};
    for (int z = 0; z < kRow; ++z) {
        for (int x = 0; x < kRow; ++x) {
            SourceVertex& s = v[static_cast<std::size_t>(z * kRow + x)];
            const float h = at(cx + x, cz + z);
            s.position = Vec3{static_cast<float>(x) * cell, h, static_cast<float>(z) * cell};
            s.normal = normal(cx + x, cz + z);
            s.uv = Vec2{static_cast<float>(x) / kChunk, static_cast<float>(z) / kChunk};
            range.x = std::min(range.x, h);
            range.y = std::max(range.y, h);
        }
    }
    // How far each detail level is from the truth, at the points it leaves out.
    const Grid& shared = grid();
    out.lods = shared.lods;
    for (int l = 1; l < kTerrainLods; ++l) {
        const int s = 1 << l;
        float error = out.lods[static_cast<std::size_t>(l) - 1].error;
        for (int z = 0; z < kRow; ++z) {
            for (int x = 0; x < kRow; ++x) {
                const int qx = std::min(x / s, kChunk / s - 1) * s;
                const int qz = std::min(z / s, kChunk / s - 1) * s;
                const float u = static_cast<float>(x - qx) / static_cast<float>(s);
                const float w = static_cast<float>(z - qz) / static_cast<float>(s);
                const float a = at(cx + qx, cz + qz);
                const float d = at(cx + qx + s, cz + qz + s);
                const float mid = w >= u ? at(cx + qx, cz + qz + s) : at(cx + qx + s, cz + qz);
                const float h = w >= u ? a + (mid - a) * w + (d - mid) * u : a + (mid - a) * u + (d - mid) * w;
                error = std::max(error, std::fabs(h - at(cx + x, cz + z)));
            }
        }
        out.lods[static_cast<std::size_t>(l)].error = error;
    }
    const float drop = out.lods.back().error * 2 + cell * 0.1f;
    for (int i = 0; i < kRow; ++i) {
        const int from[4] = {i, kChunk * kRow + i, i * kRow, i * kRow + kChunk};
        for (int b = 0; b < 4; ++b) {
            SourceVertex& s = v[static_cast<std::size_t>(kRow * kRow + b * kRow + i)];
            s = v[static_cast<std::size_t>(from[b])];
            s.position.y -= drop;
        }
    }
    out.vertices.resize(v.size());
    for (std::size_t i = 0; i < v.size(); ++i) out.vertices[i] = AssetLibrary::pack(v[i]);
    if (chunk == 0) out.indices = shared.indices;  // The renderer uses those of the first chunk for all.
    const float width = kChunk * cell;
    out.boundsMin = Vec3{0, range.x - drop, 0};
    out.boundsMax = Vec3{width, range.y, width};
    out.center = (out.boundsMin + out.boundsMax) * 0.5f;
    out.radius = length(out.boundsMax - out.boundsMin) * 0.5f;
}

int TerrainAsset::layerAt(float px, float pz) const {
    if (cells == 0) return 0;
    const auto index = [&](float v) { return std::clamp(static_cast<int>(std::lround(v / cell + static_cast<float>(cells) * 0.5f)), 0, cells); };
    const std::uint32_t w = weights[static_cast<std::size_t>(index(pz)) * static_cast<std::size_t>(side()) + static_cast<std::size_t>(index(px))];
    int best = 0;
    for (int i = 1; i < kLayers; ++i) {
        if ((w >> (8 * i) & 255u) > (w >> (8 * best) & 255u)) best = i;
    }
    return best;
}

TerrainRect applyBrush(TerrainAsset& t, const TerrainBrush& b, const Vec2& center, float seconds) {
    const float half = static_cast<float>(t.cells) * 0.5f;
    const float gx = center.x / t.cell + half;
    const float gz = center.y / t.cell + half;
    const float r = b.radius / t.cell;
    TerrainRect rect{std::max(static_cast<int>(std::ceil(gx - r)), 0), std::max(static_cast<int>(std::ceil(gz - r)), 0), std::min(static_cast<int>(std::floor(gx + r)), t.cells),
                     std::min(static_cast<int>(std::floor(gz + r)), t.cells)};
    if (rect.empty()) return rect;
    if (b.mode == TerrainBrush::Erode) {
        const float area = 3.14159f * r * r;
        return erodeTerrain(t, rect, static_cast<int>(area * b.strength * seconds * 6) + 1, b.seed);
    }
    std::vector<float> smooth;
    if (b.mode == TerrainBrush::Smooth) {
        const int reach = std::max(1, static_cast<int>(r * 0.12f));
        const int w = rect.x1 - rect.x0 + 1;
        smooth.resize(static_cast<std::size_t>(w * (rect.z1 - rect.z0 + 1)));
        for (int z = rect.z0; z <= rect.z1; ++z) {
            for (int x = rect.x0; x <= rect.x1; ++x) {
                float sum = 0;
                for (int k = -1; k <= 1; ++k) {
                    for (int j = -1; j <= 1; ++j) sum += t.clamped(x + j * reach, z + k * reach);
                }
                smooth[static_cast<std::size_t>((z - rect.z0) * w + x - rect.x0)] = sum / 9;
            }
        }
    }
    const float reach = b.strength * seconds;
    for (int z = rect.z0; z <= rect.z1; ++z) {
        for (int x = rect.x0; x <= rect.x1; ++x) {
            const float f = falloff(calc::hypot(static_cast<float>(x) - gx, static_cast<float>(z) - gz) * t.cell, b);
            if (f <= 0) continue;
            float& h = t.at(x, z);
            const float follow = 1 - calc::exp(-reach * 10 * f);
            switch (b.mode) {
                case TerrainBrush::Raise: h += reach * f * b.radius; break;
                case TerrainBrush::Lower: h -= reach * f * b.radius; break;
                case TerrainBrush::Smooth: h = mathLerp(h, smooth[static_cast<std::size_t>((z - rect.z0) * (rect.x1 - rect.x0 + 1) + x - rect.x0)], follow); break;
                case TerrainBrush::Flatten: h = mathLerp(h, b.target, follow); break;
                case TerrainBrush::Noise: {
                    const float px = static_cast<float>(x) * t.cell / b.radius;
                    const float pz = static_cast<float>(z) * t.cell / b.radius;
                    h += reach * f * b.radius * (noise(px * 2.5f, pz * 2.5f, b.seed) + 0.5f * noise(px * 5.1f, pz * 5.1f, b.seed + 1));
                    break;
                }
                case TerrainBrush::Paint: t.weightAt(x, z) = paint(t.weightAt(x, z), b.layer, follow); break;
                default: break;
            }
        }
    }
    return rect;
}

TerrainRect erodeTerrain(TerrainAsset& t, const TerrainRect& area, int drops, std::uint32_t seed) {
    std::mt19937 random(seed);
    const auto unit = [&] { return static_cast<float>(random() >> 8) / 16777216.0f; };
    TerrainRect touched = area;
    constexpr int kReach = 2;
    float brush[2 * kReach + 1][2 * kReach + 1];
    float sum = 0;
    for (int z = -kReach; z <= kReach; ++z) {
        for (int x = -kReach; x <= kReach; ++x) sum += brush[z + kReach][x + kReach] = std::max(0.0f, 2.6f - calc::hypot(static_cast<float>(x), static_cast<float>(z)));
    }
    for (auto& row : brush) {
        for (float& f : row) f /= sum;
    }
    for (int i = 0; i < drops; ++i) {
        float x = static_cast<float>(area.x0) + unit() * static_cast<float>(area.x1 - area.x0);
        float z = static_cast<float>(area.z0) + unit() * static_cast<float>(area.z1 - area.z0);
        float dx = 0;
        float dz = 0;
        float speed = 1;
        float water = 1;
        float soil = 0;
        for (int step = 0; step < 40; ++step) {
            const int ix = static_cast<int>(x);
            const int iz = static_cast<int>(z);
            if (x < 0 || z < 0 || ix >= t.cells || iz >= t.cells) break;
            const float u = x - static_cast<float>(ix);
            const float v = z - static_cast<float>(iz);
            const float a = t.at(ix, iz);
            const float b = t.at(ix + 1, iz);
            const float c = t.at(ix, iz + 1);
            const float d = t.at(ix + 1, iz + 1);
            const float height = mathLerp(mathLerp(a, b, u), mathLerp(c, d, u), v);
            dx = dx * 0.1f - mathLerp(b - a, d - c, v) * 0.9f;
            dz = dz * 0.1f - mathLerp(c - a, d - b, u) * 0.9f;
            const float l = calc::hypot(dx, dz);
            if (l < 1e-6f) break;
            dx /= l;
            dz /= l;
            const float nx = x + dx;
            const float nz = z + dz;
            if (nx < 0 || nz < 0 || nx >= static_cast<float>(t.cells) || nz >= static_cast<float>(t.cells)) break;
            const int jx = static_cast<int>(nx);
            const int jz = static_cast<int>(nz);
            const float p = nx - static_cast<float>(jx);
            const float q = nz - static_cast<float>(jz);
            const float fall = mathLerp(mathLerp(t.at(jx, jz), t.at(jx + 1, jz), p), mathLerp(t.at(jx, jz + 1), t.at(jx + 1, jz + 1), p), q) - height;
            const float capacity = std::max(-fall / t.cell, 0.01f) * speed * water * 4 * t.cell;
            if (soil > capacity || fall > 0) {
                const float leave = fall > 0 ? std::min(fall, soil) : (soil - capacity) * 0.3f;
                soil -= leave;
                t.at(ix, iz) += leave * (1 - u) * (1 - v);
                t.at(ix + 1, iz) += leave * u * (1 - v);
                t.at(ix, iz + 1) += leave * (1 - u) * v;
                t.at(ix + 1, iz + 1) += leave * u * v;
            } else {
                const float take = std::min((capacity - soil) * 0.3f, -fall);
                for (int bz = -kReach; bz <= kReach; ++bz) {
                    for (int bx = -kReach; bx <= kReach; ++bx) {
                        const int qx = ix + bx;
                        const int qz = iz + bz;
                        if (qx < 0 || qz < 0 || qx > t.cells || qz > t.cells) continue;
                        t.at(qx, qz) -= take * brush[bz + kReach][bx + kReach];
                    }
                }
                soil += take;
            }
            touched.add({std::max(ix - kReach, 0), std::max(iz - kReach, 0), std::min(ix + kReach, t.cells), std::min(iz + kReach, t.cells)});
            speed = std::sqrt(std::max(speed * speed - fall / t.cell * 4, 0.01f));
            water *= 0.97f;
            x = nx;
            z = nz;
        }
    }
    return touched;
}

void generateTerrain(TerrainAsset& t, const TerrainRecipe& r) {
    const float half = static_cast<float>(t.cells) * 0.5f;
    for (int z = 0; z <= t.cells; ++z) {
        for (int x = 0; x <= t.cells; ++x) {
            const float px = (static_cast<float>(x) - half) * t.cell / r.feature;
            const float pz = (static_cast<float>(z) - half) * t.cell / r.feature;
            // Bent coordinates look less like noise and more like rock.
            const float wx = px + 0.35f * noise(px * 0.9f + 7, pz * 0.9f, r.seed + 11);
            const float wz = pz + 0.35f * noise(px * 0.9f, pz * 0.9f + 3, r.seed + 12);
            float hills = 0;
            float ridges = 0;
            float scale = 1;
            float size = 0.5f;
            float previous = 1;
            for (int o = 0; o < 7; ++o) {
                const float n = noise(wx * scale, wz * scale, r.seed + static_cast<std::uint32_t>(o) * 31);
                hills += n * size;
                const float sharp = (1 - std::fabs(n)) * (1 - std::fabs(n));
                ridges += sharp * size * previous;  // Detail gathers on the ridges, valleys stay smooth.
                previous = sharp;
                scale *= 2.03f;
                size *= 0.48f;
            }
            const float h = mathLerp(hills * 0.5f + 0.35f, ridges * 0.9f - 0.1f, std::clamp(r.ridges, 0.0f, 1.0f));
            const float d = calc::hypot(px, pz) * r.feature;
            float keep = 1;
            if (r.flatMiddle > 0) {
                keep = std::clamp((d - r.flatMiddle) / (r.flatMiddle * 1.5f), 0.0f, 1.0f);
                keep = keep * keep * (3 - 2 * keep);
            }
            t.at(x, z) = h * r.height * keep;
        }
    }
    if (r.erosion > 0) {
        const int drops = static_cast<int>(static_cast<float>(r.erosion) * 0.01f * static_cast<float>(t.cells) * static_cast<float>(t.cells));
        erodeTerrain(t, {0, 0, t.cells, t.cells}, drops, r.seed + 99);
    }
    t.updateBlocks(0, 0, t.cells, t.cells);
}

void autoPaint(TerrainAsset& t, float steep, float snowLine) {
    const float limit = calc::cos(radians(std::clamp(steep, 1.0f, 89.0f)));
    const auto blend = [](float a, float b, float v) {
        const float s = std::clamp((v - a) / (b - a), 0.0f, 1.0f);
        return s * s * (3 - 2 * s);
    };
    for (int z = 0; z <= t.cells; ++z) {
        for (int x = 0; x <= t.cells; ++x) {
            const float wx = static_cast<float>(x) * t.cell;
            const float wz = static_cast<float>(z) * t.cell;
            const float n = noise(wx / 14, wz / 14, 5) + 0.5f * noise(wx / 5, wz / 5, 6);
            const float up = t.normal(x, z).y;
            const float h = t.at(x, z);
            const float around = (t.clamped(x - 3, z) + t.clamped(x + 3, z) + t.clamped(x, z - 3) + t.clamped(x, z + 3)) * 0.25f;
            std::uint32_t w = 255u;
            w = paint(w, 1, blend(0.08f, 0.4f, (around - h) / t.cell + n * 0.12f) * 0.9f);
            w = paint(w, 3, blend(snowLine - 3, snowLine + 3, h + n * 4));
            w = paint(w, 2, 1 - blend(limit - 0.05f, limit + 0.05f, up + n * 0.03f));
            t.weightAt(x, z) = w;
        }
    }
}

}  // namespace orange
