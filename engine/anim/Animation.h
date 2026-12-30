#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "engine/scene/Scene.h"

struct cgltf_data;

namespace orange {

class AssetLibrary;

struct BonePose {
    Vec3 position{};
    Quat rotation{};
    Vec3 scale{1, 1, 1};
};

// Keys are baked to a fixed rate on import. Sampling is then an index and one blend, with no key search.
struct AnimationClip {
    static constexpr float kRate = 30.0f;
    struct Track {
        int node = 0;
        std::vector<BonePose> keys;
    };
    std::string name;
    float duration = 0;
    std::vector<Track> tracks;
};

// The node hierarchy of an imported model. Parents always come before their children.
struct Rig {
    struct Node {
        std::string name;
        int parent = -1;
        BonePose rest;
        bool moves = false;  // Is a joint or animated, itself or through a parent.
    };
    // What the vertex shader indexes: one entry per joint of every skin in the file.
    struct Joint {
        int node = 0;
        Mat4 inverseBind{};
    };
    std::string name;
    std::vector<Node> nodes;
    std::vector<Joint> joints;
    std::vector<AnimationClip> clips;

    int findNode(const std::string& node) const;
    int findClip(const std::string& clip) const;
    // Fills one matrix per node, relative to the model root.
    void pose(int clip, float time, int fromClip, float fromTime, float blend, std::vector<Mat4>& out) const;
};

struct PaletteMatrix {
    float rows[12];
};

// Advances Animator components with the simulation and builds joint matrices for the renderer.
class AnimationSystem {
public:
    void advance(Scene& scene, AssetLibrary& assets, float dt);

    // Called while rendering. lag is how far the picture is behind the last tick, in seconds.
    void buildPalettes(Scene& scene, AssetLibrary& assets, const Vec3& eye, float lag);
    // 1 based offset of the joint matrices for a mesh under an Animator, or 0 for a rigid mesh.
    std::uint32_t paletteFor(Scene& scene, Entity mesh) const;
    const std::vector<PaletteMatrix>& palettes() const { return palettes_; }
    bool boneTransform(Scene& scene, AssetLibrary& assets, Entity animator, const std::string& bone, Mat4& world);

    static Entity animatorOf(Scene& scene, Entity e);
    int posesBuilt() const { return posesBuilt_; }
    std::uint64_t layoutVersion() const { return layout_; }

private:
    struct Slot {
        std::uint32_t offset = 0;
        std::uint32_t count = 0;
        std::uint64_t stamp = 0;
    };
    std::vector<PaletteMatrix> palettes_;
    std::unordered_map<Entity, Slot> slots_;
    std::vector<Mat4> scratch_;
    std::uint64_t frame_ = 0;
    std::uint64_t layout_ = 1;
    int posesBuilt_ = 0;
};

// Reads the node tree, skins and clips of a glTF file. jointBase[i] is where skin i starts in rig.joints.
Rig readRig(const cgltf_data& data, std::vector<int>& nodeIndex, std::vector<int>& jointBase);

}  // namespace orange
