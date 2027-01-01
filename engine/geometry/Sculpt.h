#pragma once

#include <cstdint>
#include <utility>
#include <vector>

#include "engine/geometry/PolyMesh.h"

namespace orange {

struct MeshAsset;

struct SculptBrush {
    enum Mode { Raise, Inflate, Smooth, Flatten, Pinch, Grab };
    static constexpr const char* kModes[] = {"Raise", "Inflate", "Smooth", "Flatten", "Pinch", "Grab"};
    int mode = Raise;
    float radius = 0.4f;    // Meters.
    float strength = 0.5f;  // 0 to 1.
    float hardness = 0.2f;  // Part of the radius with full strength.
    bool mirror = false;    // The same on the other side of x = 0.
    bool lower = false;     // The other way around: in instead of out.
};

// Moves the points of a shape with a brush. It knows who is whose neighbor, and which vertices on the GPU belong to
// which point. So one touch costs what the brush covers, and not what the shape has. Good as long as faces stay as
// they are: afterwards reset() again.
class Sculptor {
public:
    void reset(const PolyMesh& mesh);
    bool empty() const { return starts_.empty(); }
    // The nearest face that looks this way, or -1. Way needs no length: distance is in multiples of it.
    int ray(const PolyMesh& mesh, const Vec3& from, const Vec3& way, float& distance) const;

    // Holds on to what is under the brush. Grab moves that, and the others can only reach what hangs together with it.
    void begin(const PolyMesh& mesh);
    // One touch. Returns false if nothing moved. What moved is in touched().
    bool dab(PolyMesh& mesh, const SculptBrush& brush, const Vec3& at, int face, float seconds);
    bool grab(PolyMesh& mesh, const SculptBrush& brush, const Vec3& at, int face, const Vec3& by);  // By: since begin().
    void touch(const std::vector<std::pair<int, Vec3>>& points);  // They were moved by somebody else.
    const std::vector<int>& touched() const { return touched_; }
    // Since begin(): every point that moved, and where it was.
    std::vector<std::pair<int, Vec3>> moved(const PolyMesh& mesh) const;
    std::vector<int> under(const PolyMesh& mesh, const Vec3& at, int face, float radius) const;  // Faces.

    // What a shape looks like while it is worked on, without detail levels. One mesh for each material.
    void build(const PolyMesh& mesh, std::vector<MeshAsset>& out);
    // Brings that up to date after a touch. Says for each material if something changed.
    std::vector<bool> refresh(const PolyMesh& mesh, std::vector<MeshAsset*>& meshes);

private:
    struct List {  // Many short lists in one.
        std::vector<int> first, all;
        const int* begin(int i) const { return all.data() + first[static_cast<std::size_t>(i)]; }
        const int* end(int i) const { return all.data() + first[static_cast<std::size_t>(i) + 1]; }
    };
    std::vector<std::pair<int, float>> reach(const PolyMesh& mesh, const SculptBrush& brush, const Vec3& at, int face) const;
    Vec3 pointNormal(const PolyMesh& mesh, int point) const;
    Vec3 vertexNormal(const PolyMesh& mesh, int vertex) const;
    bool touch(PolyMesh& mesh, const SculptBrush& brush, const Vec3& at, int face, float seconds);

    std::vector<Vec3> starts_;  // Where the points were at begin().
    List faces_, neighbors_;    // Of each point.
    std::vector<std::uint32_t> triangles_;  // Points.
    std::vector<int> triangleFace_;
    std::vector<Vec3> normals_;  // Of faces.
    std::vector<int> touched_;
    std::vector<std::pair<int, float>> held_[2];
    mutable std::vector<std::uint8_t> marks_;  // Of points. All 0 between calls.

    // For the picture.
    struct Corner {
        int face, corner, slot, place;  // Place: which vertex of its material.
    };
    std::vector<Corner> vertices_;
    List blend_;      // Faces that a vertex takes its normal from.
    List vertexOf_;   // Vertices that take something from a face.
};

}  // namespace orange
