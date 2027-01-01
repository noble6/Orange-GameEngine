#pragma once

#include <string>
#include <vector>

#include "engine/scene/Components.h"

namespace orange {

class PolyMesh;
struct Rig;

// The bones of a shape that is modeled here, and the clips they play. Imported models bring a Rig of their own; fill()
// turns these into the same thing, so that graphs, ragdolls, limbs and attachments do not know the difference.
struct ShapeBones {
    static constexpr int kMost = 1000;

    struct Bone {
        std::string name;
        int parent = -1;  // Comes before its children.
        Vec3 from{};
        Vec3 to{0, 1, 0};
        float roll = 0;     // Degrees around itself.
        bool holds = true;  // Takes part when the skin is shared out.
        bool operator==(const Bone& o) const;
    };
    // How a bone is turned, moved and scaled from where it rests, along its own axes: y runs from its start to its end.
    struct Key {
        float time = 0;
        BonePose pose;
    };
    struct Track {
        int bone = 0;
        std::vector<Key> keys;  // By time.
    };
    struct Clip {
        std::string name;
        float length = 1;
        bool loop = true;     // The last key goes over into the first one.
        bool smooth = true;   // Or straight from key to key.
        std::vector<Track> tracks;
        Track* track(int bone);
        const Track* track(int bone) const;
    };
    using Pose = std::vector<BonePose>;  // One per bone.

    std::vector<Bone> bones;
    std::vector<Clip> clips;
    bool empty() const { return bones.empty(); }
    bool sameAs(const ShapeBones& o) const;

    // ---- Where bones are
    int find(const std::string& name) const;
    std::string freeName(const std::string& wish) const;
    Mat4 rest(int bone) const;  // In the space of the shape.
    void place(const Pose& pose, std::vector<Mat4>& out) const;
    bool below(int bone, int top) const;  // Or the same one.
    std::vector<int> childrenOf(int bone) const;
    // The name on the other side: LeftHand and RightHand, hand.L and hand.R. Empty if the name has no side.
    static std::string otherSide(const std::string& name);
    int mirrorOf(int bone) const;  // Itself if it has no side, -1 if the other one is missing.

    // ---- Changing them. Shares and tracks follow.
    int add(const std::string& name, int parent, const Vec3& from, const Vec3& to);
    // Moves the start or the end, and with it every end that lies in the same place.
    void moveEnd(int bone, bool end, const Vec3& to);
    bool remove(int bone, PolyMesh& mesh);   // What it held goes to its parent, or to a child.
    bool split(int bone, int parts, PolyMesh& mesh);
    bool setParent(int bone, int parent, PolyMesh& mesh);
    int mirror(int axis);  // Makes or moves the bones of the other side. Returns how many.
    void transform(const Mat4& by);
    void tidy(PolyMesh* mesh);  // Parents first.
    // The usual bones of somebody who stands upright and looks along -z, as large as this box.
    static ShapeBones human(const Vec3& lo, const Vec3& hi);

    // ---- Skin
    // Shares the points out among the bones: warmth that spreads from each bone to the skin it can see, and along it.
    bool share(PolyMesh& mesh) const;
    // After a modeling step: points that are new take what the old skin had there. Axis: the step mirrored along it.
    void carry(const PolyMesh& before, PolyMesh& now, int axis = -1) const;
    void mirrorSkin(PolyMesh& mesh, int axis, bool fromNegative) const;
    // Paints towards this much of a bone. The others make room. Returns false if nothing changed.
    static bool paint(PolyMesh& mesh, int point, int bone, float to, float amount);
    // Points with how much each becomes like its neighbors.
    static void soften(PolyMesh& mesh, const std::vector<std::vector<int>>& neighbors, const std::vector<std::pair<int, float>>& points);

    // ---- Clips
    int findClip(const std::string& name) const;
    BonePose poseAt(const Clip& clip, const Track& track, float time) const;
    void sample(int clip, float time, Pose& out) const;  // -1: at rest.
    void setKey(int clip, int bone, float time, const BonePose& pose);
    bool removeKeys(int clip, float time, const std::vector<int>& only);  // Empty: of all bones.
    bool moveKeys(int clip, float from, float to, const std::vector<int>& only);
    Pose mirrored(const Pose& pose, int axis = 0) const;
    // Turns that many bones above so that the start of this one gets there, as far as they reach. It keeps its direction.
    void reach(Pose& pose, int bone, const Vec3& target, int chain) const;

    void fill(Rig& rig) const;
    void save(Json& j) const;
    bool load(const Json& j);
};

}  // namespace orange
