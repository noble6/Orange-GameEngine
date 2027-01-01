#pragma once

#include <cstdint>
#include <unordered_map>
#include <memory>
#include <vector>

#include "engine/physics/PhysicsWorld.h"
#include "engine/scene/Scene.h"

namespace orange {

class AssetLibrary;

// Where characters can stand, found by looking down through every static collider on a fine grid. Each column can
// hold several floors, so bridges, stairs and houses work. Paths follow the grid and are then pulled straight.
class NavMap {
public:
    // Reads a scene as physics sees it. Uses all processors, the result does not depend on how many there are.
    void build(Scene& scene, AssetLibrary& assets, const NavArea& settings, const Vec3& center);
    // Looks again at a part of it, after something there was built, moved or dug.
    void rebuild(Scene& scene, AssetLibrary& assets, const Vec3& lo, const Vec3& hi);
    bool empty() const { return spans_.empty(); }
    void clear();

    // The nearest place to stand, looking up to reach meters to the side and up or down.
    bool nearest(const Vec3& point, float reach, Vec3& out) const;
    // Corners from a to b, both included. If b cannot be reached the path leads as near as possible and complete is
    // false. Returns false only when a is nowhere near walkable ground.
    // With partial, a long path ends after the first hundred meters or so and partial tells that it goes on.
    bool path(const Vec3& a, const Vec3& b, std::vector<Vec3>& out, bool* complete = nullptr, bool* partial = nullptr);
    // Whether one can walk straight from a to b. stop is as far as it goes.
    bool clear(const Vec3& a, const Vec3& b, Vec3* stop = nullptr) const;
    // A place that can be reached from center within the radius. pick is any random number.
    bool randomPoint(const Vec3& center, float radius, std::uint64_t pick, Vec3& out);
    // The ground height near a point that is on the map.
    bool height(const Vec3& point, float& y) const;

    const NavArea& settings() const { return settings_; }
    std::size_t spanCount() const { return spans_.size(); }
    int lastExpanded() const { return expanded_; }
    float cell() const { return cell_; }
    double buildMs() const { return buildMs_; }
    std::uint64_t version() const { return version_; }  // No two maps in one program have the same one.
    // For drawing: every walkable cell with its column and which sides are an edge.
    template <class Fn>
    void each(Fn&& fn) const {
        for (int z = 0; z < depth_; ++z) {
            for (int x = 0; x < width_; ++x) {
                for (std::uint32_t i = first_[column(x, z)]; i < first_[column(x, z) + 1]; ++i) {
                    if (!open_[i]) continue;
                    int edges = 0;  // Sides without a neighbour, in the order of the links.
                    for (int d = 0; d < 4; ++d) edges |= spans_[i].link[d] == kNone || !open_[spans_[i].link[d]] ? 1 << d : 0;
                    fn(center(x, z, spans_[i].y), x, z, edges);
                }
            }
        }
    }

private:
    static constexpr int kTile = 32;
    static constexpr std::uint32_t kNone = 0xFFFFFFFFu;
    struct Span {
        float y = 0;
        std::uint32_t link[4] = {kNone, kNone, kNone, kNone};  // +x, -x, +z, -z.
        float border = 0;  // Cells to the nearest edge or wall.
        std::uint32_t region = kNone;
    };
    // Cells of one tile that hang together. Long paths are planned over these first.
    struct Region {
        Vec3 lo{};
        Vec3 hi{};
        std::uint32_t island = 0;
        std::uint32_t firstLink = 0;
        std::uint32_t links = 0;
    };
    std::uint32_t islandOf(std::uint32_t span) const { return regions_[spans_[span].region].island; }
    void connectRegions();
    // Marks the regions a path from one cell to another may use.
    // Returns the region after most steps, or kNone when the goal comes first.
    std::uint32_t corridor(std::uint32_t start, std::uint32_t goal, const Vec3& from, const Vec3& to, int most);
    // The cell of a region that is nearest to a point.
    std::uint32_t nearestIn(const Region& r, const Vec3& p, float& best, std::uint32_t id) const;
    std::size_t column(int x, int z) const { return static_cast<std::size_t>(z) * static_cast<std::size_t>(width_) + static_cast<std::size_t>(x); }
    Vec3 center(int x, int z, float y) const { return Vec3{origin_.x + (static_cast<float>(x) + 0.5f) * cell_, y, origin_.z + (static_cast<float>(z) + 0.5f) * cell_}; }
    void sample(const PhysicsWorld& world, const std::vector<std::pair<Water, Mat4>>& waters, int tileX, int tileZ, std::vector<float>& heights, std::vector<std::uint16_t>& counts) const;
    void assemble();
    std::uint32_t find(const Vec3& point, float reach, bool usable) const;
    std::uint32_t step(std::uint32_t span, int direction) const { return spans_[span].link[direction]; }
    // Walks from a span along a line. Returns the last span and how much of the way was possible.
    std::uint32_t walk(std::uint32_t from, const Vec3& a, const Vec3& b, float& part) const;
    template <class Task>
    static void parallel(int count, Task&& task);

    NavArea settings_;
    Vec3 origin_{};
    float cell_ = 0.25f;
    int width_ = 0;
    int depth_ = 0;
    std::vector<std::vector<float>> tileHeights_;  // Before linking, kept for rebuild().
    std::vector<std::vector<std::uint16_t>> tileCounts_;
    std::vector<std::uint32_t> first_;  // By column, with one more at the end.
    std::vector<Span> spans_;
    std::vector<std::uint8_t> open_;  // Far enough from edges for the agent.
    std::vector<std::uint32_t> columnOf_;
    std::vector<Region> regions_;
    std::vector<std::uint32_t> regionLinks_;
    double buildMs_ = 0;
    std::uint64_t version_ = 0;

    // Search state, reused. A stamp instead of clearing.
    struct Node {
        float cost = 0;
        std::uint32_t from = kNone;
        std::uint32_t stamp = 0;
        bool done = false;
    };
    std::vector<Node> nodes_;
    std::vector<Node> regionNodes_;
    std::vector<std::uint32_t> allowed_;  // By region, the stamp of the search that may use it.
    std::uint32_t stamp_ = 0;
    int expanded_ = 0;
};

// Finds paths for every NavAgent and walks it there, around the others.
class NavSystem {
public:
    void start(Scene& scene, AssetLibrary& assets);
    void stop();
    void update(Scene& scene, PhysicsWorld& physics, float dt);
    bool send(Scene& scene, Entity e, const Vec3& target);
    void halt(Scene& scene, Entity e);
    // After something was built or removed in a box. Agents on their way look for a new path.
    void rebuild(Scene& scene, AssetLibrary& assets, const Vec3& lo, const Vec3& hi);
    // Agents that came to the end of their path in the last update.
    const std::vector<Entity>& arrived() const { return arrived_; }
    std::uint64_t nextPick() { return ++picks_ * 0x9E3779B97F4A7C15ull; }
    NavMap map;

    struct State {
        std::vector<Entity> waiting, arrived;
        std::uint64_t picks = 0, updates = 0;
        std::shared_ptr<const NavMap> map;
    };
    void keep(State& out) const;  // The map is large, and only copied again after it has changed.
    void putBack(const State& state);

private:
    mutable std::shared_ptr<const NavMap> copy_;
    static constexpr int kBudget = 20000;  // Cells looked at per tick. More requests wait for the next one.
    std::vector<Entity> waiting_;
    std::vector<Entity> arrived_;
    std::uint64_t picks_ = 0;
    std::uint64_t updates_ = 0;
};

}  // namespace orange
