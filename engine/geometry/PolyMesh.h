#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "engine/anim/ShapeBones.h"
#include "engine/core/Math.h"
#include "engine/scene/Reflect.h"

namespace orange {

struct SourceVertex;

// What the modeling tools work on: points, and faces with any number of corners. Faces run counter-clockwise seen from
// outside. Two faces are neighbors when they use the same two points.
struct PolyFace {
    std::vector<int> points;
    std::vector<Vec2> uv;  // One per corner, or empty: then the picture lies on the face by its size in meters.
    int slot = 0;          // Which material, counted within the object.
    Vec2 shift{};          // Of the picture, in repeats.
    float angle = 0;       // Degrees.
    Vec2 repeat{1, 1};     // Per meter.
};

// Which bones a point follows, and how much. The shares add up to 1, or are all 0: then it follows the first bone.
struct PolyWeights {
    std::array<std::uint16_t, 4> bone{};
    std::array<float, 4> share{};
    float of(int which) const;
    bool operator==(const PolyWeights&) const = default;
};

using PolyEdge = std::pair<int, int>;  // The smaller number first.

// What is selected, and what an operation leaves selected.
struct PolySelection {
    enum Mode { Points, Edges, Faces };
    int mode = Faces;
    std::vector<int> points;
    std::vector<PolyEdge> edges;
    std::vector<int> faces;
    bool empty() const { return mode == Points ? points.empty() : (mode == Edges ? edges.empty() : faces.empty()); }
    void clear();
    bool operator==(const PolySelection&) const = default;
};

class PolyMesh {
public:
    std::vector<Vec3> points;
    std::vector<PolyFace> faces;
    // One per point, or none. The tools below leave them as they are: ShapeBones::carry() brings them over afterwards.
    std::vector<PolyWeights> weights;
    float smooth = 30;  // Faces that meet at less than this many degrees look like one round surface.

    static PolyEdge edge(int a, int b) { return a < b ? PolyEdge{a, b} : PolyEdge{b, a}; }

    // ---- Questions
    Vec3 normal(int face) const;  // Of length 1, or 0 for a face without area.
    Vec3 center(int face) const;
    float area(int face) const;
    float volume() const;  // Only means something for a closed mesh.
    int slots() const;
    // Faces at each edge.
    std::map<PolyEdge, std::vector<int>> edges() const;
    bool closed() const;  // Every edge has two faces that run through it in opposite directions.
    std::string check() const;  // What is wrong with it, or nothing.
    // The same selection in terms of another mode: a face's points, or the faces whose points are all there.
    PolySelection as(const PolySelection& s, int mode) const;
    std::vector<int> pointsOf(const PolySelection& s) const;
    std::vector<int> triangles(int face) const;  // Corner numbers, three per triangle.
    Vec2 uvAt(int face, int corner) const;
    // Edges that go on straight, and edges on the other side of four-sided faces.
    std::vector<PolyEdge> loop(PolyEdge start) const;
    std::vector<PolyEdge> ring(PolyEdge start) const;
    PolySelection grow(const PolySelection& s) const;
    PolySelection shrink(const PolySelection& s) const;
    std::vector<int> connected(int face) const;
    std::vector<std::vector<int>> islands(const std::vector<int>& which) const;  // Groups of faces that share edges.
    std::vector<int> coplanar(int face, float degrees = 1) const;  // Neighbors that lie in the same plane, and theirs.

    // ---- Changes. Each works on a selection and leaves what it made selected. They return false when there was nothing
    // to do, and have then changed nothing.
    bool move(const PolySelection& s, const Mat4& by);
    bool extrude(PolySelection& s, float distance, bool separate = false);  // Faces, or open edges.
    bool inset(PolySelection& s, float width, float depth, bool separate = false);
    bool bevel(PolySelection& s, float width, int steps);  // Edges, or all edges of faces.
    bool loopCut(PolySelection& s, int cuts, float slide);  // Through the ring of each selected edge. Slide: -1 to 1.
    bool subdivide(PolySelection& s, int times);
    bool bridge(PolySelection& s, int steps, float twist);  // Two faces or two open rings of edges.
    bool fill(PolySelection& s);                            // Points or edges around a hole.
    bool remove(PolySelection& s);
    bool dissolve(PolySelection& s);  // Takes edges or points away without leaving a hole.
    bool mergePoints(PolySelection& s, const Vec3* at = nullptr);  // All into one.
    bool connect(PolySelection& s);  // A new edge between selected points of a face.
    bool flip(PolySelection& s);
    bool duplicate(PolySelection& s);
    bool setSlot(const PolySelection& s, int slot);
    // Cuts through everything, or through the selected faces. keep: 0 both sides, 1 in front of the plane, -1 behind it.
    // Then the cut is closed with a face.
    bool cut(PolySelection& s, const Vec3& on, const Vec3& normal, int keep, bool onlySelected);
    void mirror(int axis, bool weld);
    void rounder(int times);  // Every face becomes four, and everything gets smoother.
    int weld(float distance);  // Returns how many points went away.
    // Lays all faces out flat in a picture, without overlap and as large as they are. Cuts where faces turn away by more
    // than that many degrees, and along seams. Margin is part of the picture. Returns the number of pieces.
    int unwrap(float degrees = 60, const std::vector<PolyEdge>& seams = {}, float margin = 0.01f);
    // How the picture lies is a matter of corners from here on, and no longer of sizes and angles.
    void fixPicture(const std::vector<int>& which);
    std::vector<std::vector<int>> pieces() const;  // Groups of faces that lie next to each other in the picture as well.
    // Turns by degrees and scales around a place in the picture, then moves.
    bool placePicture(const std::vector<int>& which, const Vec2& around, float angle, const Vec2& scale, const Vec2& by);
    // Lays the pieces out next to each other again, and leaves how each is cut. even: all with the same grain.
    int packPicture(float margin = 0.01f, bool even = true);
    Vec2 grain(int face) const;  // Pictures per meter, along where it is pressed together least and most.
    bool flatten(const PolySelection& s);  // Into the plane that fits best.

    PolyMesh part(const std::vector<int>& which) const;
    void append(const PolyMesh& other, const Mat4& place);
    void tidy();  // Drops points that nobody uses, and faces without area.

    // ---- In and out
    // Of one material, as triangles. -1: of all.
    void build(int slot, std::vector<SourceVertex>& vertices, std::vector<std::uint32_t>& indices) const;
    static PolyMesh fromTriangles(const std::vector<Vec3>& positions, const std::vector<Vec2>& uvs, const std::vector<std::uint32_t>& indices);
    Json save() const;
    bool load(const Json& json);

private:
    std::vector<int> map_;  // Where points went in the last tidy().
    Vec3 inward(int face, int corner, bool before) const;
    void insertPoint(int a, int b, int middle, float t);  // On the edge, in every face that has it.
    void straighten(const std::vector<int>& which);        // Takes points out that only lie on a straight edge.
    int splitFace(int face, int a, int b);  // Returns the new face, or -1.
    void uniteAll(const std::vector<int>& which);  // Neighbors in one plane. What is no longer needed keeps no points.
    friend class Combiner;
};

// a and b together, a without b, or what both share. Both have to be closed. Without a result, trouble says why.
// Materials of b keep their numbers.
enum class Combine { Add, Subtract, Intersect };
PolyMesh combine(const PolyMesh& a, const PolyMesh& b, Combine how, std::string* trouble = nullptr);

// A .shape file: what the editor models, and what belongs on it. The first material is the one of the object that shows
// the shape, the others are named here.
struct ShapeAsset {
    std::string name;
    PolyMesh mesh;
    ShapeBones bones;                    // What moves it. An Animator finds them by the name of the shape.
    ShapeBones rigged;                   // What its rig was made from.
    std::vector<std::string> materials;  // For slot 1 and on. An empty name means the first material again.
    std::uint64_t revision = 0;          // Counts changes, but not those that a Sculptor shows.
    int built = 0;                       // Meshes that were made from it, one per slot.
    bool unsaved = false;                // Changed here. Then a file that changes does not replace it.
    std::filesystem::file_time_type modified{};

    Json save() const;
    bool load(const Json& json);
    bool read(const std::filesystem::path& file);
    bool write(const std::filesystem::path& file) const;  // All of it or nothing.
};

// Starting shapes. They stand on the ground, around the origin.
struct PolyRecipe {
    enum Kind { Box, Plane, Cylinder, Cone, Sphere, Pipe, Stairs, Ramp, Arch, Wall, Room };
    static constexpr const char* kKinds[] = {"Box", "Plane", "Cylinder", "Cone", "Sphere", "Pipe", "Stairs", "Ramp", "Arch", "Wall with a door", "Room"};
    int kind = Box;
    Vec3 size{2, 2, 2};
    int sides = 16;      // Around.
    int steps = 8;       // Up, or along.
    float thick = 0.25f;  // Of walls.
    Vec2 opening{1, 2};  // Width and height of a door.
};
PolyMesh make(const PolyRecipe& recipe);
// A footprint in the xz plane, pulled up.
PolyMesh prism(const std::vector<Vec3>& footprint, float height);

}  // namespace orange
