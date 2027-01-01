#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "engine/anim/AnimGraph.h"
#include "engine/scene/Scene.h"

struct cgltf_data;

namespace orange {

class AssetLibrary;
class LimbSystem;
class RagdollSystem;

BonePose blendPose(const BonePose& a, const BonePose& b, float t);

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
        bool shape = false;  // Not a place: its position is how much there is of three shape keys.
        bool moves = false;  // Is a joint or animated, itself or through a parent.
    };
    // What the vertex shader indexes: one entry per joint of every skin in the file.
    struct Joint {
        int node = 0;
        Mat4 inverseBind{};
    };
    // Shape keys that clips animate. They are mixed like bones are.
    struct Shapes {
        int mesh = 0;   // In the file.
        int first = 0;  // Node. Each holds three.
        int count = 0;
    };
    std::vector<Shapes> shapes;
    std::string name;
    std::uint64_t version = 1;  // Goes up when the file was read again.
    std::vector<Node> nodes;
    std::vector<Joint> joints;
    std::vector<AnimationClip> clips;

    int findNode(const std::string& node) const;
    int findClip(const std::string& clip) const;
    // One pose per node in its parent, and matrices relative to the model root.
    void pose(int clip, float time, int fromClip, float fromTime, float blend, std::vector<Mat4>& out) const;
    void sample(int clip, float time, std::vector<BonePose>& pose) const;
    void place(const std::vector<BonePose>& pose, std::vector<Mat4>& out) const;
};

struct PaletteMatrix {
    float rows[12];
};

// Advances Animator components with the simulation and builds joint matrices for the renderer.
class AnimationSystem {
public:
    void advance(Scene& scene, AssetLibrary& assets, float dt);

    // Called while rendering. lag is how far the picture is behind the last tick, in seconds.
    // Looks up all graphs now, so that poses can then be made on several threads.
    void prepareGraphs(Scene& scene, AssetLibrary& assets);
    void buildPalettes(Scene& scene, AssetLibrary& assets, const Vec3& eye, float lag);
    // 1 based offset of the joint matrices for a mesh under an Animator, or 0 for a rigid mesh.
    // shaped says that it is the block of a mesh with shape keys instead, which names its joint matrices.
    std::uint32_t paletteFor(Scene& scene, Entity mesh, bool& shaped) const;
    std::uint32_t paletteFor(Scene& scene, Entity mesh) const {
        bool shaped = false;
        return paletteFor(scene, mesh, shaped);
    }
    const std::vector<PaletteMatrix>& palettes() const { return palettes_; }
    bool boneTransform(Scene& scene, AssetLibrary& assets, Entity animator, const std::string& bone, Mat4& world);

    // Sets a parameter of the graph. Returns false if the animator has none of that name.
    bool setParameter(AssetLibrary& assets, Animator& a, const std::string& name, float value);
    // Moments marked in states that were passed in the last advance().
    const std::vector<std::pair<Entity, std::string>>& events() const { return events_; }

    // Every node relative to the model, as it was lag seconds before the last tick.
    void poseOf(Scene& scene, AssetLibrary& assets, Entity animator, float lag, std::vector<Mat4>& out);
    // The same as the clips have it, now, without limbs and ragdolls.
    void plainPose(Scene& scene, AssetLibrary& assets, Entity animator, std::vector<Mat4>& out);
    // The editor poses these itself, as if nothing else moved them. One pose per node, in its parent.
    std::unordered_map<Entity, std::vector<BonePose>> held;
    const RagdollSystem* ragdolls = nullptr;
    const LimbSystem* limbs = nullptr;

    static Entity animatorOf(Scene& scene, Entity e);
    int posesBuilt() const { return posesBuilt_; }
    std::uint64_t layoutVersion() const { return layout_; }

private:
    // A graph with the clips and bones of one rig looked up.
    struct Binding {
        std::uint64_t version = 0;
        std::uint64_t rig = 0;
        std::vector<std::vector<std::vector<int>>> clips;  // By layer, state and motion.
        std::vector<std::vector<bool>> bones;              // By layer. Empty: all.
    };
    const Binding& bind(const AnimGraph& graph, const Rig& rig);
    // Makes the playback fit a graph that is new or was edited.
    static void prepare(const AnimGraph& graph, AnimPlayback& p);
    void advanceGraph(Entity e, Animator& a, const AnimGraph& graph, const Rig& rig, float dt);
    // Mixes the motions of a state. Returns false if it has none.
    // Seconds one pass through a state takes, from the clips it mixes.
    static float lengthOf(const AnimGraph::State& state, const std::vector<int>& clips, const AnimPlayback& p, const Rig& rig);
    static bool poseState(const AnimGraph::State& state, const std::vector<int>& clips, const AnimPlayback& p, float phase, const Rig& rig, std::vector<BonePose>& out);
    // How much a layer counts right now, with its pose in out.
    float poseLayer(const AnimGraph& graph, const Binding& b, const Rig& rig, const AnimPlayback& p, std::size_t layer, float lag, std::vector<BonePose>& out) const;
    void pose(Scene& scene, AssetLibrary& assets, Entity e, const Rig& rig, float lag, bool shown, std::vector<Mat4>& out);
    void posePlain(AssetLibrary& assets, const Animator& a, const Rig& rig, float lag, std::vector<Mat4>& out);
    std::map<std::pair<const AnimGraph*, const Rig*>, Binding> bindings_;
    std::vector<std::pair<Entity, std::string>> events_;

    struct Slot {
        std::uint32_t offset = 0;
        std::uint32_t count = 0;
        std::uint64_t stamp = 0;
        std::vector<Vec3> shapes;  // Of every shape node of the rig.
    };
    // Written as rows: how many pairs, the joint matrices or 0, then pairs of key and share.
    static constexpr std::uint32_t kShapeBlock = 2;
    static constexpr std::size_t kShapePairs = (kShapeBlock * 12 - 2) / 2;
    struct Shaped {
        Entity mesh = kNoEntity;
        Entity animator = kNoEntity;
        Entity keys = kNoEntity;
    };
    std::vector<Shaped> shaped_;
    std::unordered_map<Entity, std::uint32_t> shapedOffsets_;
    std::uint32_t joints_ = 0;
    void buildShapes(Scene& scene, AssetLibrary& assets);
    std::vector<PaletteMatrix> palettes_;
    std::unordered_map<Entity, Slot> slots_;
    std::uint64_t frame_ = 0;
    std::uint64_t layout_ = 1;
    int posesBuilt_ = 0;
};

// Reads the node tree, skins and clips of a glTF file. jointBase[i] is where skin i starts in rig.joints.
Rig readRig(const cgltf_data& data, std::vector<int>& nodeIndex, std::vector<int>& jointBase);

}  // namespace orange
