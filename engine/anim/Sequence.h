#pragma once
// Plays Sequence components: values over time, camera shots, clips, sounds, subtitles and calls into scripts.

#include <string>
#include <unordered_map>
#include <vector>

#include "engine/scene/Scene.h"

namespace orange {

class AssetLibrary;
class AudioEngine;

// The tracks of a Sequence in a form that is quick to play.
struct SequenceTracks {
    enum Kind { Value, Camera, Event, Sound, Text, Clip };
    enum Ease { Smooth, Linear, Hold };
    enum Shape { Step, Number, Vector, Turn };  // Step values change at once: text, switches, choices.
    struct Key {
        float time = 0;
        int ease = Smooth;
        Vec4 value;
        Json raw;
        Entity camera = kNoEntity;  // None is the camera of the game.
        float extra = 0;            // Blend of a shot, volume of a sound, length of a text.
    };
    struct Track {
        Kind kind = Value;
        Shape shape = Step;
        Entity target = kNoEntity;
        std::string component;
        std::string field;
        std::vector<Key> keys;
        std::size_t source = 0;  // Its place in the component.
    };
    std::vector<Track> tracks;

    static SequenceTracks read(Scene& scene, Entity owner);
};

// Who shows the picture. from is where a blend started.
struct Shot {
    bool active = false;
    Entity camera = kNoEntity;
    Entity from = kNoEntity;
    float mix = 1;
};

// The thing that a track or key means: {"id", "name"}. Things below the owner come first, so copies of a whole
// subtree move their own parts.
Entity sequenceTarget(Scene& scene, Entity owner, const Json& reference);

// Any reflected field of any component, by name. "Entity" has "active".
bool readField(Scene& scene, Entity e, const std::string& component, const std::string& field, Json& out);
bool writeField(Scene& scene, Entity e, const std::string& component, const std::string& field, const Json& value);
SequenceTracks::Shape shapeOf(const std::string& component, const std::string& field, const Json& value);

Vec4 sampleKeys(const SequenceTracks::Track& track, float time);
Json sampleJson(const SequenceTracks::Track& track, float time);
Shot sampleShot(const SequenceTracks::Track& track, float time);

class SequenceSystem {
public:
    void start(Scene& scene);  // Those that play by themselves.
    void clear();
    void play(Scene& scene, Entity e, float from = 0);
    // finish jumps to the end, as for a scene that the player skips. Events on the way still happen.
    void stop(Scene& scene, AssetLibrary& assets, AudioEngine* audio, Entity e, bool finish);
    void advance(Scene& scene, AssetLibrary& assets, AudioEngine* audio, float dt);

    Shot shot;
    std::vector<std::string> subtitles;                  // Of this tick.
    std::vector<std::pair<Entity, std::string>> events;  // Since the scripts last heard.
    std::vector<Entity> ended;

private:
    struct Running {
        SequenceTracks tracks;
        std::vector<std::pair<Entity, std::string>> graphs;  // Put aside while a track chooses the clips.
    };
    void step(Scene& scene, AssetLibrary& assets, AudioEngine* audio, Entity e, Sequence& s, Running& r, float from, float to);
    void end(Scene& scene, Entity e, Running& r);
    std::unordered_map<Entity, Running> running_;
};

}  // namespace orange
