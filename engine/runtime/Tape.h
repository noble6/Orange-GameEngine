#pragma once
// A play session as what went into it: the scene, the seed, the saved progress and the input of every tick. The
// simulation is deterministic, so this is all it takes to see any moment again, on any day. A minute is some
// kilobytes.

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "engine/scene/Scene.h"

namespace orange {

class World;
struct WorldState;

// The runs of bytes in which two states of equal size differ, and back. applyRuns is false if the data is damaged.
void putRuns(std::vector<std::uint8_t>& out, const std::vector<std::uint8_t>& before, const std::vector<std::uint8_t>& now);
bool applyRuns(const std::vector<std::uint8_t>& in, std::size_t& at, std::vector<std::uint8_t>& state);

class Tape {
public:
    enum Mode { Off, Record, Replay };

    ~Tape();
    Tape();
    Tape(const Tape&) = delete;
    Tape& operator=(const Tape&) = delete;

    // Starts to play the open scene and records it. The scene is loaded from its saved form first, exactly as every
    // replay will do.
    void record(World& world, unsigned seed);
    // Starts the recorded session over. The world is left before its first tick.
    void rewind(World& world);
    // Forgets what comes after this moment and records on from here.
    void takeOver(World& world);
    void eject(World& world);

    // Moments that are kept whole while it runs, to come back to any other one quickly. The further apart the longer
    // it has run, so that there are never more than kMarks.
    static constexpr std::size_t kMarks = 40;
    static constexpr std::size_t kMarkBytes = std::size_t{400} << 20;
    bool marks = false;
    // Goes to the last one that is not after this tick, if that is closer than where the world is now.
    bool jump(World& world, std::uint32_t tick);
    void forget() { marked_.clear(); }  // When the game itself was changed.
    void edited() { clean_ = false; }  // By hand, which is not on the tape: keeps nothing more until it goes back.
    std::size_t markCount() const { return marked_.size(); }

    // World calls these around every tick.
    void before(World& world);
    void after(World& world);

    Mode mode() const { return mode_; }
    std::uint32_t position() const { return position_; }  // In ticks since the start.
    std::uint32_t length() const { return length_; }
    std::int64_t differs() const { return differs_; }  // First tick where a replay was seen to go another way, or -1.
    bool empty() const { return start_.is_null(); }
    std::size_t bytes() const { return data_.size(); }

    // While recording, everything is also written here, a second at a time. So the file survives a crash.
    bool stream(const std::string& path);
    void closeFile();
    bool save(const std::string& path) const;
    bool load(const std::string& path, std::string* error = nullptr);

private:
    bool readTick(std::vector<std::uint8_t>& state);
    void mark(World& world);
    struct Mark {
        std::uint32_t position = 0;
        std::size_t cursor = 0;
        std::vector<std::uint8_t> state;
        std::shared_ptr<WorldState> world;
        std::size_t bytes = 0;
    };
    std::vector<Mark> marked_;  // By position.
    std::uint32_t markEvery_ = 300;
    bool clean_ = true;
    Mode mode_ = Off;
    Json start_;                       // scene, seed, saves, actions, project.
    std::vector<std::uint8_t> data_;   // One entry per tick, see Tape.cpp.
    std::vector<std::uint8_t> state_;  // Input of the last tick.
    std::size_t cursor_ = 0;
    std::uint32_t position_ = 0;
    std::uint32_t length_ = 0;
    std::int64_t differs_ = -1;
    std::FILE* file_ = nullptr;
    std::size_t written_ = 0;
};

}  // namespace orange
