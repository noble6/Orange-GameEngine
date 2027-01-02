#include <algorithm>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <queue>
#include <thread>

#include "engine/assets/AssetLibrary.h"
#include "engine/nav/Navigation.h"
#include "engine/physics/HeightField.h"
#include "engine/water/Water.h"
#include "engine/core/Calc.h"

namespace orange {
namespace {

// A part of a triangle inside a square, seen from above.
bool clipHeights(const Vec3 v[3], float x0, float z0, float x1, float z1, float& lo, float& hi) {
    Vec3 poly[8] = {v[0], v[1], v[2]};
    int count = 3;
    const auto cut = [&](auto&& distance) {
        Vec3 out[8];
        int n = 0;
        for (int i = 0; i < count; ++i) {
            const Vec3& a = poly[i];
            const Vec3& b = poly[(i + 1) % count];
            const float da = distance(a);
            const float db = distance(b);
            if (da >= 0) out[n++] = a;
            if ((da >= 0) != (db >= 0)) out[n++] = a + (b - a) * (da / (da - db));
        }
        count = std::min(n, 7);
        std::copy(out, out + count, poly);
    };
    cut([&](const Vec3& p) { return p.x - x0; });
    if (count > 0) cut([&](const Vec3& p) { return x1 - p.x; });
    if (count > 0) cut([&](const Vec3& p) { return p.z - z0; });
    if (count > 0) cut([&](const Vec3& p) { return z1 - p.z; });
    if (count == 0) return false;
    lo = FLT_MAX;
    hi = -FLT_MAX;
    for (int i = 0; i < count; ++i) {
        lo = std::min(lo, poly[i].y);
        hi = std::max(hi, poly[i].y);
    }
    return true;
}

}  // namespace

template <class Task>
void NavMap::parallel(int count, Task&& task) {
    const int threads = std::clamp(static_cast<int>(std::thread::hardware_concurrency()), 1, std::min(count, 16));
    if (threads <= 1) {
        for (int i = 0; i < count; ++i) task(i);
        return;
    }
    std::atomic<int> next{0};
    std::vector<std::thread> workers;
    for (int t = 0; t < threads; ++t) {
        workers.emplace_back([&] {
            for (int i = next++; i < count; i = next++) task(i);
        });
    }
    for (std::thread& w : workers) w.join();
}

void NavMap::clear() {
    spans_.clear();
    first_.clear();
    open_.clear();
    nodes_.clear();
    regions_.clear();
    regionLinks_.clear();
    tileHeights_.clear();
    tileCounts_.clear();
    width_ = depth_ = 0;
    version_ = 0;
}

void NavMap::build(Scene& scene, AssetLibrary& assets, const NavArea& settings, const Vec3& middle) {
    clear();
    settings_ = settings;
    cell_ = std::clamp(settings.cell, 0.05f, 5.0f);
    origin_ = middle - settings.size * 0.5f;
    const auto cells = [&](float size) { return std::clamp((static_cast<int>(std::ceil(size / cell_)) + kTile - 1) / kTile, 1, 128) * kTile; };
    width_ = cells(settings.size.x);
    depth_ = cells(settings.size.z);
    const std::size_t tiles = static_cast<std::size_t>(width_ / kTile * (depth_ / kTile));
    tileHeights_.resize(tiles);
    tileCounts_.resize(tiles);
    rebuild(scene, assets, origin_, origin_ + Vec3{static_cast<float>(width_) * cell_, 0, static_cast<float>(depth_) * cell_});
}

void NavMap::rebuild(Scene& scene, AssetLibrary& assets, const Vec3& lo, const Vec3& hi) {
    if (width_ == 0) return;
    const auto begin = std::chrono::steady_clock::now();
    PhysicsWorld world;
    world.start(scene, &assets);
    std::vector<std::pair<Water, Mat4>> waters;
    for (std::size_t i = 0; i < scene.pool<Water>().size(); ++i) {
        const Entity e = scene.pool<Water>().entities()[i];
        if (scene.activeInHierarchy(e)) waters.emplace_back(scene.pool<Water>().data()[i], scene.transform(e).world);
    }
    const auto tileOf = [&](float v, float origin, int limit) { return std::clamp(static_cast<int>(std::floor((v - origin) / (cell_ * kTile))), 0, limit / kTile - 1); };
    std::vector<std::pair<int, int>> tiles;
    for (int z = tileOf(lo.z - cell_, origin_.z, depth_); z <= tileOf(hi.z + cell_, origin_.z, depth_); ++z) {
        for (int x = tileOf(lo.x - cell_, origin_.x, width_); x <= tileOf(hi.x + cell_, origin_.x, width_); ++x) tiles.emplace_back(x, z);
    }
    parallel(static_cast<int>(tiles.size()), [&](int i) {
        const auto [x, z] = tiles[static_cast<std::size_t>(i)];
        const std::size_t t = static_cast<std::size_t>(z * (width_ / kTile) + x);
        sample(world, waters, x, z, tileHeights_[t], tileCounts_[t]);
    });
    assemble();
    static std::atomic<std::uint64_t> versions{0};
    version_ = ++versions;
    buildMs_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
}

// Finds the floors in every column of a tile.
void NavMap::sample(const PhysicsWorld& world, const std::vector<std::pair<Water, Mat4>>& waters, int tileX, int tileZ, std::vector<float>& heights, std::vector<std::uint16_t>& counts) const {
    heights.clear();
    counts.assign(kTile * kTile, 0);
    struct Block {
        float lo, hi;
        bool exact;  // Not widened by half a cell.
    };
    std::vector<std::vector<float>> floors(kTile * kTile);
    std::vector<std::vector<Block>> blocks(kTile * kTile);
    std::vector<float> cover(kTile * kTile, -FLT_MAX);  // Everything below a terrain is inside of it.
    const float slope = calc::cos(radians(settings_.maxSlope));
    const float x0 = origin_.x + static_cast<float>(tileX * kTile) * cell_;
    const float z0 = origin_.z + static_cast<float>(tileZ * kTile) * cell_;
    const float x1 = x0 + kTile * cell_;
    const float z1 = z0 + kTile * cell_;
    const float bottom = origin_.y;
    const float top = origin_.y + settings_.size.y;
    const auto cellsOf = [&](float lo, float hi, float origin, int& a, int& b) {
        a = std::max(static_cast<int>(std::floor((lo - origin) / cell_)), 0);
        b = std::min(static_cast<int>(std::floor((hi - origin) / cell_)), kTile - 1);
    };
    for (const PhysicsWorld::Body& body : world.bodies_) {
        if (body.type != RigidBody::Static || body.trigger || body.character) continue;
        if (body.aabbMin.x > x1 + cell_ || body.aabbMax.x < x0 - cell_ || body.aabbMin.z > z1 + cell_ || body.aabbMax.z < z0 - cell_ || body.aabbMin.y > top || body.aabbMax.y < bottom) continue;
        if (body.mesh != nullptr) {
            const Quat inverse = conjugate(body.rotation);
            // The column of the tile in the space of the mesh.
            Vec3 lo{FLT_MAX, FLT_MAX, FLT_MAX};
            Vec3 hi = -lo;
            const float low = std::max(bottom, body.aabbMin.y);
            const float high = std::min(top + settings_.agentHeight, body.aabbMax.y);
            for (int c = 0; c < 8; ++c) {
                const Vec3 corner{(c & 1) != 0 ? x1 : x0, (c & 2) != 0 ? high : low, (c & 4) != 0 ? z1 : z0};
                const Vec3 p = rotate(inverse, corner - body.position) * Vec3{1 / body.meshScale.x, 1 / body.meshScale.y, 1 / body.meshScale.z};
                lo = minVec(lo, p);
                hi = maxVec(hi, p);
            }
            const bool flipped = body.meshScale.x * body.meshScale.y * body.meshScale.z < 0;
            const bool land = body.mesh->terrain();
            body.mesh->query(lo, hi, [&](const CollisionMesh::Triangle& t) {
                Vec3 v[3];
                for (int i = 0; i < 3; ++i) v[i] = body.position + rotate(body.rotation, t.v[i] * body.meshScale);
                if (flipped) std::swap(v[1], v[2]);
                const Vec3 n = normalizedOrZero(cross(v[1] - v[0], v[2] - v[0]));
                const bool walkable = n.y >= slope;
                int ax = 0;
                int bx = 0;
                int az = 0;
                int bz = 0;
                cellsOf(std::min({v[0].x, v[1].x, v[2].x}), std::max({v[0].x, v[1].x, v[2].x}), x0, ax, bx);
                cellsOf(std::min({v[0].z, v[1].z, v[2].z}), std::max({v[0].z, v[1].z, v[2].z}), z0, az, bz);
                for (int z = az; z <= bz; ++z) {
                    for (int x = ax; x <= bx; ++x) {
                        const std::size_t c = static_cast<std::size_t>(z * kTile + x);
                        if (n.y > 0.01f) {
                            const float px = x0 + (static_cast<float>(x) + 0.5f) * cell_;
                            const float pz = z0 + (static_cast<float>(z) + 0.5f) * cell_;
                            const auto side = [&](const Vec3& a, const Vec3& b) { return (b.z - a.z) * (px - a.x) - (b.x - a.x) * (pz - a.z); };
                            if (side(v[0], v[1]) >= -1e-5f && side(v[1], v[2]) >= -1e-5f && side(v[2], v[0]) >= -1e-5f) {
                                const float y = v[0].y - (n.x * (px - v[0].x) + n.z * (pz - v[0].z)) / n.y;
                                if (walkable) floors[c].push_back(y);
                                if (land) cover[c] = std::max(cover[c], y);
                            }
                        }
                        if (walkable) continue;
                        float a = 0;
                        float b = 0;
                        const float cx = x0 + static_cast<float>(x) * cell_;
                        const float cz = z0 + static_cast<float>(z) * cell_;
                        if (clipHeights(v, cx, cz, cx + cell_, cz + cell_, a, b)) blocks[c].push_back({a, b, true});
                    }
                }
            });
            continue;
        }
        PhysicsWorld::Body wide = body;  // So that a wall thinner than a cell is not missed.
        if (body.shape == Collider::Box) {
            const Vec3 up = rotate(conjugate(body.rotation), Vec3{0, 1, 0});
            const float e = cell_ * 0.5f;
            const float m = std::max({std::fabs(up.x), std::fabs(up.y), std::fabs(up.z)});
            wide.half += Vec3{std::fabs(up.x) < m ? e : 0, std::fabs(up.y) < m ? e : 0, std::fabs(up.z) < m ? e : 0};
        } else {
            wide.radius += cell_ * 0.5f;
        }
        int ax = 0;
        int bx = 0;
        int az = 0;
        int bz = 0;
        cellsOf(body.aabbMin.x - cell_, body.aabbMax.x + cell_, x0, ax, bx);
        cellsOf(body.aabbMin.z - cell_, body.aabbMax.z + cell_, z0, az, bz);
        const float reach = body.aabbMax.y - body.aabbMin.y + 4;
        for (int z = az; z <= bz; ++z) {
            for (int x = ax; x <= bx; ++x) {
                const std::size_t c = static_cast<std::size_t>(z * kTile + x);
                const Vec3 above{x0 + (static_cast<float>(x) + 0.5f) * cell_, body.aabbMax.y + 2, z0 + (static_cast<float>(z) + 0.5f) * cell_};
                const Vec3 below{above.x, body.aabbMin.y - 2, above.z};
                RayHit a;
                RayHit b;
                if (PhysicsWorld::rayBody(body, above, Vec3{0, -1, 0}, reach, a) && PhysicsWorld::rayBody(body, below, Vec3{0, 1, 0}, reach, b)) {
                    if (a.normal.y >= slope) floors[c].push_back(a.point.y);
                    blocks[c].push_back({b.point.y, a.point.y, true});
                }
                if (PhysicsWorld::rayBody(wide, above, Vec3{0, -1, 0}, reach, a) && PhysicsWorld::rayBody(wide, below, Vec3{0, 1, 0}, reach, b)) blocks[c].push_back({b.point.y, a.point.y, false});
            }
        }
    }
    const float step = settings_.stepHeight;
    for (std::size_t c = 0; c < floors.size(); ++c) {
        std::sort(floors[c].begin(), floors[c].end());
        float last = -FLT_MAX;
        float shallow = -FLT_MAX;
        for (const auto& [water, at] : waters) {
            const float px = x0 + (static_cast<float>(c % kTile) + 0.5f) * cell_;
            const float pz = z0 + (static_cast<float>(c / kTile) + 0.5f) * cell_;
            if (coversWater(water, at, px, pz)) shallow = std::max(shallow, at.m[3][1] - settings_.maxWater);
        }
        for (const float y : floors[c]) {
            if (y < shallow) continue;
            if (y < bottom || y > top || y < cover[c] - 0.05f) continue;
            bool free = true;
            for (const Block& b : blocks[c]) {
                // Standing inside of something, or something in the way between knee and head.
                if (b.exact && b.lo < y - 0.02f && b.hi > y + 0.02f) free = false;
                if (b.lo < y + settings_.agentHeight && b.hi > y + step) free = false;
            }
            if (!free) continue;
            if (y - last < 0.05f) {
                heights.back() = last = y;  // Two bodies that touch.
                continue;
            }
            heights.push_back(y);
            ++counts[c];
            last = y;
        }
    }
}

// Joins the tiles, links neighbours, and measures how far everything is from an edge.
void NavMap::assemble() {
    const int tilesX = width_ / kTile;
    first_.assign(static_cast<std::size_t>(width_) * static_cast<std::size_t>(depth_) + 1, 0);
    for (int z = 0; z < depth_; ++z) {
        for (int x = 0; x < width_; ++x) first_[column(x, z) + 1] = tileCounts_[static_cast<std::size_t>(z / kTile * tilesX + x / kTile)][static_cast<std::size_t>(z % kTile * kTile + x % kTile)];
    }
    for (std::size_t i = 1; i < first_.size(); ++i) first_[i] += first_[i - 1];
    spans_.assign(first_.back(), Span{});
    columnOf_.resize(spans_.size());
    for (int tz = 0; tz < depth_ / kTile; ++tz) {
        for (int tx = 0; tx < tilesX; ++tx) {
            const std::size_t t = static_cast<std::size_t>(tz * tilesX + tx);
            std::size_t at = 0;
            for (int z = 0; z < kTile; ++z) {
                for (int x = 0; x < kTile; ++x) {
                    const std::size_t c = column(tx * kTile + x, tz * kTile + z);
                    for (std::uint32_t i = first_[c]; i < first_[c + 1]; ++i) {
                        spans_[i].y = tileHeights_[t][at++];
                        columnOf_[i] = static_cast<std::uint32_t>(c);
                    }
                }
            }
        }
    }
    const float climb = std::max(settings_.stepHeight, cell_ * calc::tan(radians(std::min(settings_.maxSlope, 80.0f)))) + 0.01f;
    parallel(depth_, [&](int z) {
        const int dx[4] = {1, -1, 0, 0};
        const int dz[4] = {0, 0, 1, -1};
        for (int x = 0; x < width_; ++x) {
            for (std::uint32_t i = first_[column(x, z)]; i < first_[column(x, z) + 1]; ++i) {
                for (int d = 0; d < 4; ++d) {
                    const int nx = x + dx[d];
                    const int nz = z + dz[d];
                    if (nx < 0 || nz < 0 || nx >= width_ || nz >= depth_) continue;
                    float best = climb;
                    for (std::uint32_t k = first_[column(nx, nz)]; k < first_[column(nx, nz) + 1]; ++k) {
                        const float difference = std::fabs(spans_[k].y - spans_[i].y);
                        if (difference > best) continue;
                        best = difference;
                        spans_[i].link[d] = k;
                    }
                }
            }
        }
    });
    // A link counts only when both ends agree, or a path could go up where it cannot come down.
    for (std::uint32_t i = 0; i < spans_.size(); ++i) {
        for (int d = 0; d < 4; ++d) {
            const std::uint32_t k = spans_[i].link[d];
            if (k != kNone && spans_[k].link[d ^ 1] != i) spans_[i].link[d] = kNone;
        }
    }
    // Distance to the nearest edge, spreading from cells that miss a neighbour.
    std::vector<std::uint32_t> queue;
    for (std::uint32_t i = 0; i < spans_.size(); ++i) {
        Span& s = spans_[i];
        const bool edge = s.link[0] == kNone || s.link[1] == kNone || s.link[2] == kNone || s.link[3] == kNone;
        s.border = edge ? 0.5f : FLT_MAX;
        if (edge) queue.push_back(i);
    }
    const float needed = settings_.agentRadius / cell_;
    for (std::size_t q = 0; q < queue.size(); ++q) {
        const std::uint32_t i = queue[q];
        const float at = spans_[i].border;
        if (at > needed + 8) continue;  // Further than anyone asks.
        const auto reach = [&](std::uint32_t k, float cost) {
            if (k == kNone || spans_[k].border <= at + cost + 1e-3f) return;
            spans_[k].border = at + cost;
            queue.push_back(k);
        };
        for (int d = 0; d < 4; ++d) {
            const std::uint32_t k = spans_[i].link[d];
            reach(k, 1);
            if (k != kNone && d < 2) {
                reach(spans_[k].link[2], 1.4142f);
                reach(spans_[k].link[3], 1.4142f);
            }
        }
    }
    open_.assign(spans_.size(), 0);
    for (std::size_t i = 0; i < spans_.size(); ++i) open_[i] = spans_[i].border + 0.01f >= needed;
    connectRegions();
    nodes_.assign(spans_.size(), Node{});
    stamp_ = 0;
}

void NavMap::connectRegions() {
    const int tilesX = width_ / kTile;
    const auto tileOf = [&](std::uint32_t span) {
        const int x = static_cast<int>(columnOf_[span]) % width_;
        const int z = static_cast<int>(columnOf_[span]) / width_;
        return z / kTile * tilesX + x / kTile;
    };
    regions_.clear();
    std::vector<std::uint32_t> queue;
    std::vector<std::uint64_t> pairs;
    for (std::uint32_t i = 0; i < spans_.size(); ++i) {
        if (!open_[i] || spans_[i].region != kNone) continue;
        const std::uint32_t id = static_cast<std::uint32_t>(regions_.size());
        const int tile = tileOf(i);
        Region r;
        r.lo = Vec3{FLT_MAX, FLT_MAX, FLT_MAX};
        r.hi = -r.lo;
        spans_[i].region = id;
        queue.assign(1, i);
        while (!queue.empty()) {
            const std::uint32_t c = queue.back();
            queue.pop_back();
            const Vec3 p = center(static_cast<int>(columnOf_[c]) % width_, static_cast<int>(columnOf_[c]) / width_, spans_[c].y);
            r.lo = minVec(r.lo, p);
            r.hi = maxVec(r.hi, p);
            for (const std::uint32_t k : spans_[c].link) {
                if (k == kNone || !open_[k]) continue;
                if (tileOf(k) != tile) {
                    if (spans_[k].region != kNone) {
                        const std::uint64_t other = spans_[k].region;
                        pairs.push_back(other << 32 | id);
                        pairs.push_back(static_cast<std::uint64_t>(id) << 32 | other);
                    }
                } else if (spans_[k].region == kNone) {
                    spans_[k].region = id;
                    queue.push_back(k);
                }
            }
        }
        regions_.push_back(r);
    }
    std::sort(pairs.begin(), pairs.end());
    pairs.erase(std::unique(pairs.begin(), pairs.end()), pairs.end());
    regionLinks_.clear();
    for (const std::uint64_t pair : pairs) {
        Region& r = regions_[pair >> 32];
        if (r.links++ == 0) r.firstLink = static_cast<std::uint32_t>(regionLinks_.size());
        regionLinks_.push_back(static_cast<std::uint32_t>(pair));
    }
    // Islands: what cannot be reached from each other gets another number.
    std::uint32_t islands = 0;
    for (std::uint32_t i = 0; i < regions_.size(); ++i) {
        if (regions_[i].island != 0) continue;
        regions_[i].island = ++islands;
        queue.assign(1, i);
        while (!queue.empty()) {
            const Region& r = regions_[queue.back()];
            queue.pop_back();
            for (std::uint32_t k = 0; k < r.links; ++k) {
                Region& n = regions_[regionLinks_[r.firstLink + k]];
                if (n.island != 0) continue;
                n.island = islands;
                queue.push_back(regionLinks_[r.firstLink + k]);
            }
        }
    }
    regionNodes_.assign(regions_.size(), Node{});
    allowed_.assign(regions_.size(), 0);
}

namespace {
struct Open {
    float total;
    std::uint32_t id;
    bool operator<(const Open& o) const { return total != o.total ? total > o.total : id > o.id; }
};
}  // namespace

std::uint32_t NavMap::corridor(std::uint32_t start, std::uint32_t goal, const Vec3& from, const Vec3& to, int most) {
    const std::uint32_t first = spans_[start].region;
    const std::uint32_t last = spans_[goal].region;
    const auto place = [&](std::uint32_t r) { return r == first ? from : (r == last ? to : (regions_[r].lo + regions_[r].hi) * 0.5f); };
    std::priority_queue<Open> open;
    regionNodes_[first] = Node{0, kNone, stamp_, false};
    open.push({0, first});
    while (!open.empty()) {
        const std::uint32_t i = open.top().id;
        open.pop();
        if (regionNodes_[i].done) continue;
        regionNodes_[i].done = true;
        if (i == last) break;
        const Region& r = regions_[i];
        for (std::uint32_t k = 0; k < r.links; ++k) {
            const std::uint32_t n = regionLinks_[r.firstLink + k];
            Node& m = regionNodes_[n];
            if (m.stamp != stamp_) m = Node{FLT_MAX, kNone, stamp_, false};
            const float cost = regionNodes_[i].cost + length(place(n) - place(i));
            if (m.done || cost >= m.cost) continue;
            m.cost = cost;
            m.from = i;
            open.push({cost + length(to - place(n)), n});
        }
    }
    std::vector<std::uint32_t> way;
    for (std::uint32_t i = last; i != kNone; i = regionNodes_[i].from) way.push_back(i);
    std::reverse(way.begin(), way.end());
    const bool cut = static_cast<int>(way.size()) > most + 3;
    if (cut) way.resize(static_cast<std::size_t>(most) + 1);
    // With everything beside it, so that the path may cut corners.
    for (const std::uint32_t i : way) {
        const Region& r = regions_[i];
        allowed_[i] = stamp_;
        for (std::uint32_t k = 0; k < r.links; ++k) {
            const std::uint32_t n = regionLinks_[r.firstLink + k];
            allowed_[n] = stamp_;
            for (std::uint32_t j = 0; j < regions_[n].links; ++j) allowed_[regionLinks_[regions_[n].firstLink + j]] = stamp_;
        }
    }
    return cut ? way.back() : kNone;
}

std::uint32_t NavMap::nearestIn(const Region& r, const Vec3& p, float& best, std::uint32_t id) const {
    std::uint32_t found = kNone;
    const int x0 = static_cast<int>((r.lo.x - origin_.x) / cell_);
    const int z0 = static_cast<int>((r.lo.z - origin_.z) / cell_);
    const int x1 = static_cast<int>((r.hi.x - origin_.x) / cell_);
    const int z1 = static_cast<int>((r.hi.z - origin_.z) / cell_);
    for (int z = z0; z <= z1; ++z) {
        for (int x = x0; x <= x1; ++x) {
            for (std::uint32_t i = first_[column(x, z)]; i < first_[column(x, z) + 1]; ++i) {
                if (spans_[i].region != id) continue;
                const float d = distanceSquared(center(x, z, spans_[i].y), p);
                if (d >= best) continue;
                best = d;
                found = i;
            }
        }
    }
    return found;
}

std::uint32_t NavMap::find(const Vec3& p, float reach, bool usable) const {
    if (spans_.empty()) return kNone;
    const int cx = static_cast<int>(std::floor((p.x - origin_.x) / cell_));
    const int cz = static_cast<int>(std::floor((p.z - origin_.z) / cell_));
    const int range = static_cast<int>(std::ceil(reach / cell_));
    std::uint32_t best = kNone;
    float nearest = reach * reach;
    for (int r = 0; r <= range; ++r) {
        if (best != kNone && static_cast<float>((r - 1) * (r - 1)) * cell_ * cell_ > nearest) break;
        for (int z = std::max(cz - r, 0); z <= std::min(cz + r, depth_ - 1); ++z) {
            const bool full = z == cz - r || z == cz + r;
            for (int x = cx - r; x <= cx + r; x += full || r == 0 ? 1 : 2 * r) {
                if (x < 0 || x >= width_) continue;
                for (std::uint32_t i = first_[column(x, z)]; i < first_[column(x, z) + 1]; ++i) {
                    if (usable && !open_[i]) continue;
                    Vec3 away = center(x, z, spans_[i].y) - p;
                    if (std::fabs(away.x) <= cell_ * 0.5f) away.x = 0;
                    if (std::fabs(away.z) <= cell_ * 0.5f) away.z = 0;
                    const float d = lengthSquared(away);
                    if (d < nearest) {
                        nearest = d;
                        best = i;
                    }
                }
            }
        }
    }
    return best;
}

bool NavMap::nearest(const Vec3& point, float reach, Vec3& out) const {
    const std::uint32_t i = find(point, reach, true);
    if (i == kNone) return false;
    const int x = static_cast<int>(columnOf_[i]) % width_;
    const int z = static_cast<int>(columnOf_[i]) / width_;
    out = center(x, z, spans_[i].y);
    // Keep the exact place when it is in that cell already.
    if (std::fabs(point.x - out.x) <= cell_ * 0.5f) out.x = point.x;
    if (std::fabs(point.z - out.z) <= cell_ * 0.5f) out.z = point.z;
    return true;
}

bool NavMap::height(const Vec3& point, float& y) const {
    const std::uint32_t i = find(point, settings_.stepHeight + cell_ * 2, false);
    if (i == kNone) return false;
    y = spans_[i].y;
    return true;
}

std::uint32_t NavMap::walk(std::uint32_t at, const Vec3& a, const Vec3& b, float& part) const {
    int x = static_cast<int>(columnOf_[at]) % width_;
    int z = static_cast<int>(columnOf_[at]) / width_;
    const float ax = (a.x - origin_.x) / cell_;
    const float az = (a.z - origin_.z) / cell_;
    const float dx = (b.x - a.x) / cell_;
    const float dz = (b.z - a.z) / cell_;
    part = 0;
    for (int guard = 0; guard < width_ + depth_ + 4; ++guard) {
        const float tx = std::fabs(dx) < 1e-9f ? FLT_MAX : (static_cast<float>(dx > 0 ? x + 1 : x) - ax) / dx;
        const float tz = std::fabs(dz) < 1e-9f ? FLT_MAX : (static_cast<float>(dz > 0 ? z + 1 : z) - az) / dz;
        if (std::min(tx, tz) >= 1) {
            part = 1;
            return at;
        }
        const int d = tx < tz ? (dx > 0 ? 0 : 1) : (dz > 0 ? 2 : 3);
        const std::uint32_t next = step(at, d);
        part = std::max(part, std::min(tx, tz));
        if (next == kNone || !open_[next]) return at;
        at = next;
        x += d == 0 ? 1 : (d == 1 ? -1 : 0);
        z += d == 2 ? 1 : (d == 3 ? -1 : 0);
    }
    return at;
}

bool NavMap::clear(const Vec3& a, const Vec3& b, Vec3* stop) const {
    const std::uint32_t from = find(a, std::max(settings_.agentRadius * 2, cell_ * 2), true);
    if (stop != nullptr) *stop = a;
    if (from == kNone) return false;
    float part = 0;
    const std::uint32_t end = walk(from, a, b, part);
    if (stop != nullptr) {
        *stop = a + (b - a) * (part >= 1 ? 1.0f : std::max(part - 0.01f / std::max(length(b - a), 0.01f), 0.0f));
        stop->y = spans_[end].y;
    }
    return part >= 1 && std::fabs(spans_[end].y - b.y) < settings_.agentHeight;
}

bool NavMap::path(const Vec3& a, const Vec3& b, std::vector<Vec3>& out, bool* complete, bool* partial) {
    if (partial != nullptr) *partial = false;
    out.clear();
    expanded_ = 0;
    if (complete != nullptr) *complete = false;
    const std::uint32_t start = find(a, 3, true);
    if (start == kNone) return false;
    std::uint32_t goal = find(b, 3, true);
    const bool reachable = goal != kNone && islandOf(goal) == islandOf(start);
    if (complete != nullptr) *complete = reachable;
    const auto place = [&](std::uint32_t i) { return center(static_cast<int>(columnOf_[i]) % width_, static_cast<int>(columnOf_[i]) / width_, spans_[i].y); };
    Vec3 target = reachable ? place(goal) : b;

    if (!reachable) {
        // The place on our island nearest to the goal, so that the search has an end.
        float best = FLT_MAX;
        for (std::uint32_t id = 0; id < regions_.size(); ++id) {
            const Region& r = regions_[id];
            const Vec3 gap = b - minVec(maxVec(b, r.lo), r.hi);
            if (r.island != islandOf(start) || dot(gap, gap) >= best) continue;
            const std::uint32_t found = nearestIn(r, b, best, id);
            if (found != kNone) goal = found;
        }
        target = place(goal);
    }
    float part = 0;
    if (walk(start, place(start), target, part) == goal && part >= 1) {
        out = {a, reachable && distanceSquared(b, target) < cell_ * cell_ ? b : target};
        return true;
    }

    if (++stamp_ == 0) {
        nodes_.assign(spans_.size(), Node{});
        regionNodes_.assign(regions_.size(), Node{});
        allowed_.assign(regions_.size(), 0);
        stamp_ = 1;
    }
    bool whole = true;
    const std::uint32_t leg = corridor(start, goal, place(start), target, partial != nullptr ? 10 : 1 << 30);
    if (leg != kNone) {
        float best = FLT_MAX;
        goal = nearestIn(regions_[leg], (regions_[leg].lo + regions_[leg].hi) * 0.5f, best, leg);
        target = place(goal);
        *partial = true;
        whole = false;
    }
    std::priority_queue<Open> open;
    const int gx = static_cast<int>(columnOf_[goal]) % width_;
    const int gz = static_cast<int>(columnOf_[goal]) / width_;
    const auto guess = [&](std::uint32_t i) {
        const float dx = static_cast<float>(std::abs(static_cast<int>(columnOf_[i]) % width_ - gx));
        const float dz = static_cast<float>(std::abs(static_cast<int>(columnOf_[i]) / width_ - gz));
        return std::max(dx, dz) + 0.4142f * std::min(dx, dz);
    };
    nodes_[start] = Node{0, kNone, stamp_, false};
    open.push({guess(start), start});
    const float comfortable = settings_.agentRadius / cell_ + 2;
    while (!open.empty()) {
        const std::uint32_t i = open.top().id;
        open.pop();
        Node& n = nodes_[i];
        if (n.done) continue;
        n.done = true;
        ++expanded_;
        if (i == goal) break;
        const auto reach = [&](std::uint32_t k, float cost) {
            if (k == kNone || !open_[k] || allowed_[spans_[k].region] != stamp_) return;
            Node& m = nodes_[k];
            if (m.stamp != stamp_) m = Node{FLT_MAX, kNone, stamp_, false};
            if (m.done) return;
            // A little more next to walls, so that paths keep some distance where there is room.
            const float total = nodes_[i].cost + cost * (spans_[k].border < comfortable ? 1.25f : 1.0f);
            if (total >= m.cost) return;
            m.cost = total;
            m.from = i;
            open.push({total + guess(k), k});
        };
        const std::uint32_t* l = spans_[i].link;
        for (int d = 0; d < 4; ++d) reach(l[d], 1);
        for (int d = 0; d < 2; ++d) {
            for (int e = 2; e < 4; ++e) {
                // Diagonal only when both ways around the corner are open and lead to the same place.
                if (l[d] == kNone || l[e] == kNone || !open_[l[d]] || !open_[l[e]]) continue;
                if (spans_[l[d]].link[e] == spans_[l[e]].link[d]) reach(spans_[l[d]].link[e], 1.4142f);
            }
        }
    }
    std::vector<std::uint32_t> cells;
    for (std::uint32_t i = goal; i != kNone; i = nodes_[i].from) cells.push_back(i);
    std::reverse(cells.begin(), cells.end());

    // Pull it straight: from each corner on, skip to the furthest cell in plain sight.
    out.push_back(a);
    std::size_t at = 0;
    Vec3 from = place(cells[0]);
    while (at + 1 < cells.size()) {
        std::size_t good = at + 1;
        std::size_t jump = 1;
        const auto visible = [&](std::size_t k) {
            float p = 0;
            return walk(cells[at], from, place(cells[k]), p) == cells[k] && p >= 1;
        };
        while (at + jump * 2 < cells.size() && visible(at + jump * 2)) jump *= 2;
        good = std::max(good, std::min(at + jump, cells.size() - 1));
        for (std::size_t s = jump; s > 0; s /= 2) {
            while (good + s < cells.size() && visible(good + s)) good += s;
        }
        at = good;
        from = place(cells[at]);
        out.push_back(from);
    }
    if (whole && reachable && distanceSquared(b, target) < cell_ * cell_) out.back() = b;
    return true;
}

bool NavMap::randomPoint(const Vec3& middle, float radius, std::uint64_t pick, Vec3& out) {
    const std::uint32_t start = find(middle, 3, true);
    if (start == kNone) return false;
    // Try places in the circle that are on the same island. The start itself always is.
    std::uint64_t h = pick;
    for (int i = 0; i < 40; ++i) {
        h = (h ^ (h >> 31)) * 0x9E3779B97F4A7C15ull + 0x7F4A7C15ull;
        const float angle = static_cast<float>(h >> 40 & 0xFFFFu) / 65536.0f * 6.2831853f;
        const float distance = std::sqrt(static_cast<float>(h >> 20 & 0xFFFFu) / 65536.0f) * radius;
        const Vec3 p = middle + Vec3{calc::cos(angle), 0, calc::sin(angle)} * distance;
        const std::uint32_t k = find(Vec3{p.x, middle.y, p.z}, std::max(radius * 0.3f, 2.0f), true);
        if (k == kNone || islandOf(k) != islandOf(start)) continue;
        out = center(static_cast<int>(columnOf_[k]) % width_, static_cast<int>(columnOf_[k]) / width_, spans_[k].y);
        return true;
    }
    return nearest(middle, 3, out);
}

}  // namespace orange
