#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <unordered_map>
#include <vector>

#include "engine/scene/Scene.h"
#include "engine/script/ScriptMemory.h"

struct lua_State;

namespace orange {

class World;
struct CollisionEvent;

// Lua 5.4 gameplay scripts. The state has no io, os or package access, and every callback runs under an
// instruction budget, so a broken script reports an error instead of hanging or touching the system.
class ScriptEngine {
public:
    explicit ScriptEngine(World& world) : world_(world) {}
    ~ScriptEngine() { stop(); }
    ScriptEngine(const ScriptEngine&) = delete;
    ScriptEngine& operator=(const ScriptEngine&) = delete;

    void start(unsigned seed);
    void startNow(Entity e);  // Calls start() of its script, unless that has happened.
    void stop();
    bool running() const { return lua_ != nullptr; }

    void update(float dt);
    void gui(float dt);
    void dispatch(const std::vector<CollisionEvent>& events);
    void dispatch(const std::vector<std::pair<Entity, std::string>>& animationEvents);
    void sequenceEvents(const std::vector<std::pair<Entity, std::string>>& events, const std::vector<Entity>& ended);
    void arrived(const std::vector<Entity>& agents);
    void entityDestroyed(Script& script);
    // What a script wants back when its zone is loaded again: the table that its pack() returns, or null.
    Json pack(Entity e);

    // Runs a chunk from the editor console and returns its printed result.
    std::string evaluate(const std::string& code);
    int reloadChanged();  // Returns how many scripts have a new version.
    int errors() const { return errors_; }
    void report(const std::string& message);
    Entity as(Entity e) { return std::exchange(current_, e); }
    Entity current() const { return current_; }  // Whose script runs right now.

    // Reads the "properties" table of a script without running a game, for the inspector.
    static Json readProperties(const std::filesystem::path& file);

    // For scripts made of nodes. While a file is watched, it reports each step: of one entity, or of any.
    struct Seen {
        std::uint64_t tick = 0;
        std::uint64_t times = 0;
        std::vector<std::string> values;  // What came out.
    };
    void watch(const std::string& file, Entity only = kNoEntity);
    const std::string& watched() const { return watched_; }
    const std::unordered_map<int, Seen>& watchedNodes() const { return seen_; }
    void seen(Entity e, int node, std::vector<std::string> values);
    // The node that went wrong last, and why.
    const std::pair<int, std::string>* flowTrouble(const std::string& file) const {
        const auto it = flowTrouble_.find(file);
        return it == flowTrouble_.end() ? nullptr : &it->second;
    }

    World& world() { return world_; }

private:
    struct Class {
        int ref = -2;
        std::filesystem::file_time_type modified{};
        std::vector<int> nodes;  // For each line, if it is made of nodes.
        bool marked = false;
    };

public:
    // All that scripts know. Not in the middle of a call.
    struct State {
        std::shared_ptr<ScriptMemory> memory;
        ScriptMemory::Image image;
        lua_State* lua = nullptr;
        std::unordered_map<std::string, Class> classes;
        int errors = 0;
    };
    bool keep(State& out) const;
    void putBack(const State& state);

private:
    bool ensureInstance(Entity e);
    int loadClass(const std::string& file);
    // file and method are for the message if it fails.
    bool call(int args, int results, std::string_view file, const char* method = nullptr);
    int depth_ = 0;  // Of calls in calls.
    void callMethod(Entity e, const char* method, int extraArgs);

    World& world_;
    std::shared_ptr<ScriptMemory> memory_;
    lua_State* lua_ = nullptr;
    std::unordered_map<std::string, Class> classes_;
    std::string flowNames(std::string text);
    std::string watched_;
    Entity watchedEntity_ = kNoEntity;
    std::unordered_map<int, Seen> seen_;
    std::unordered_map<std::string, std::pair<int, std::string>> flowTrouble_;
    int errors_ = 0;
    Entity current_ = kNoEntity;
};

}  // namespace orange
