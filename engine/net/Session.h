#pragma once
// Playing together. The simulation is deterministic, so the machines only tell each other what was pressed: every one
// of them runs the whole game and gets the same result. Scripts need no code for it. One machine is the host. It puts
// the input of all players for a tick together and sends it around, and the tick runs once it is there.
//
// Whoever joins gets the scene as it was at the start and all input since then, and runs through it until it has caught
// up. Once a second the machines compare the fingerprints of their worlds.

#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "engine/core/Reruns.h"
#include "engine/net/Meeting.h"
#include "engine/net/Secret.h"
#include "engine/scene/Scene.h"

namespace orange {

class World;
struct WorldState;

class Session {
public:
    static constexpr int kPort = 27650;
    static constexpr int kMaxPlayers = 8;

    Session();
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    // Starts the open scene and lets others in. delay: ticks between pressing something and the tick that uses it, for
    // the host. Guests start with it and then find out by themselves how much their connection needs.
    bool host(World& world, int port, unsigned seed, int delay = 2);
    // Waits for the host and starts its scene.
    bool join(World& world, const std::string& address, int port, double seconds = 10);
    void leave(World& world);
    // Does what a script asked for with Game.host, Game.join or Game.leave. Call it between two frames. Afterwards the
    // world plays: together, or as before if that failed. Leaving, or losing the host, starts the first scene again.
    void serve(World& world, const std::string& firstScene, unsigned seed);

    // World calls these.
    void pump(World& world);
    bool ready(World& world);  // Whether the next tick can run.
    void before(World& world);
    void after(World& world);
    void catchUp(World& world);
    // For a guest: whether it runs ahead of what it knows, so that its own keys act at once. It takes the others to go
    // on with what they did last. Where that was wrong, it goes back and runs those ticks again. Once it plays.
    bool guesses() const { return active_ && !hosting() && predict && !lastSent_.empty(); }
    void step(World& world);

    std::string title;  // What others read who look for games in the local network.
    // Of the game to host, or of the one to join. All that is sent is encrypted, also without one.
    std::string password;
    // For playing over the internet without opening a port: where orange_relay runs, and whether to host there as well.
    // Guests join with the code instead of an address, or find the game in the list.
    std::string relay;
    enum Online { Offline, WithCode, Listed } online = Offline;
    std::string code() const { return meeting_ != nullptr ? meeting_->code() : code_; }  // Empty while there is none.
    static std::uint64_t contentOf(const World& world);  // Of all files that decide what happens.

    bool predict = false;
    double lag = 0;     // Seconds for there and back that a guest adds to its connection, to try out what it is like.
    double jitter = 0;  // How much later than that something may come.
    std::uint32_t shown() const { return shown_; }       // The next tick of the world that is seen.
    std::uint32_t corrected() const { return corrected_; }  // How often it went back.
    std::uint32_t repeated() const { return repeated_; }    // How many ticks it ran again for that.

    bool returns = false;  // When the host is gone: whether to go back to the first scene. Otherwise the game quits.

    bool hosting() const { return listener_ >= 0; }
    bool active() const { return active_; }
    const std::string& trouble() const { return trouble_; }  // Why it ended.
    std::uint32_t tick() const { return tick_; }             // The next one.
    std::size_t backlog() const { return bundles_.size(); }
    std::uint32_t compared() const { return compared_; }     // How many fingerprints of others were equal to the own.
    std::size_t sent() const { return sent_; }               // Bytes.
    int port() const { return port_; }
    // Seconds that the host has waited for input.
    double waited() const { return waited_; }
    // Ticks between a key and what it does.
    int ahead() const { return hosting() ? delay_ : static_cast<int>(nextInput_ - (guesses() ? shown_ : tick_)); }

private:
    using Bytes = std::vector<std::uint8_t>;
    struct Link {
        int socket = -1;
        int number = 0;      // Of the player, 0 while it is only watching.
        std::unique_ptr<Secret> secret;
        bool trusted = false;  // It sent something that only the password can have sealed.
        Bytes asks;            // Its hello, which has to wait after a wrong password.
        double born = 0;
        bool called = false;   // It comes through the relay, which has yet to say OK.
        bool relayed = false;
        bool greeted = false;
        bool wants = false;  // Has caught up and wants to play.
        Json actions;
        Bytes in, out;
        Bytes last;          // Input it sent last.
        std::uint32_t next = 0;   // Tick of the input that is expected from it.
        std::map<std::uint32_t, Bytes> inputs;
        double heard = 0;
        int margin = 100;    // How many ticks of input were there when one was needed, at worst.
        double since = 0;    // It is being waited for since then.
        double told = 0;     // When it last heard how early its input comes.
        std::map<std::uint32_t, std::uint64_t> prints;  // Of ticks that the host has yet to run.
        std::string gone;    // Why it has to go.
    };
    struct Member {
        std::uint32_t since = 0;  // The first tick that has input from this player.
        Bytes state;
    };
    static void send(Link& link, char type, const Bytes& payload);
    void greet(Link& link);
    void flush(Link& link);
    bool receive(Link& link);
    bool connected(Link& link);
    bool nextMessage(Link& link, char& type, Bytes& payload);
    void fromPlayer(Link& link, char type, const Bytes& payload);
    void fromHost(World& world, char type, const Bytes& payload);
    void seal(World& world);
    void compare(Link& link, std::uint32_t tick, std::uint64_t print);
    void report(Link& link);
    // A tick as it was put together by the host.
    struct Opened {
        struct Event {
            std::uint8_t what;
            int number;
            Json actions;
        };
        std::vector<Event> events;
        std::vector<std::pair<int, Bytes>> inputs;
    };
    // A tick that ran before its bundle was there.
    struct Guess {
        std::unique_ptr<WorldState> before;
        std::vector<std::pair<int, Bytes>> inputs;
        std::uint64_t print = 0;
        std::uint32_t aimed = 0;  // Players that looked at where they saw the others.
        bool whole = true;
    };
    bool open(const Bytes& bundle, Opened& out);
    static bool enter(World& world, const Opened& bundle);
    static void press(World& world, const std::vector<std::pair<int, Bytes>>& inputs);
    void sendInput(World& world);
    void sendPrint(std::uint64_t print);
    std::vector<std::pair<int, Bytes>> guess(std::uint32_t tick) const;
    void dropGuess();
    Bytes sample(World& world) const;
    static bool sameInputs(const std::vector<std::pair<int, Bytes>>& a, const std::vector<std::pair<int, Bytes>>& b, std::uint32_t aimed);
    void close();
    void end(World& world, const std::string& why);

    bool active_ = false;
    int listener_ = -1;
    int answers_ = -1;  // Where those who look for games ask.
    std::uint64_t id_ = 0;
    std::unique_ptr<Meeting> meeting_;
    std::string code_;  // That a guest came with.
    double patience_ = 0;  // When the next one may try a password.
    int port_ = 0;
    int delay_ = 2;
    std::uint32_t tick_ = 0;
    std::string trouble_;
    std::uint64_t content_ = 0;
    Json start_;
    std::map<int, Member> members_;
    std::vector<std::unique_ptr<Link>> links_;  // The host has one for each guest, a guest has one to the host.
    std::deque<Bytes> bundles_;                 // Ready to run.
    std::vector<Bytes> history_;                // The host keeps all, for those who join later.
    std::map<std::uint32_t, Bytes> own_;        // Of the host, for ticks to come.
    Bytes lastSent_;
    std::map<std::uint32_t, std::uint64_t> prints_;
    std::uint32_t compared_ = 0;
    std::size_t sent_ = 0;
    bool asked_ = false;
    std::uint32_t nextInput_ = 0;  // Of a guest: the tick that its next input is for.
    int change_ = 0;               // How many ticks further ahead it should send.
    double kept_ = 0;
    double waited_ = 0;

    std::deque<Guess> guesses_;  // From tick_ up to shown_.
    std::vector<std::unique_ptr<WorldState>> spare_;
    std::map<std::uint32_t, Bytes> mine_;  // What was sent, and is not back yet.
    Reruns sounds_, messages_;
    std::uint32_t shown_ = 0;
    int me_ = 0;
    std::uint32_t corrected_ = 0;
    std::uint32_t repeated_ = 0;
    std::uint32_t furthest_ = kFurthest;
    static constexpr std::uint32_t kFurthest = 24;
    float level_ = 0;   // How far ahead it has to be.
    double cost_ = 0;   // Of the last steps, in seconds.
    std::deque<std::pair<double, Bytes>> late_[2];  // In and out, with the time when it arrives.
};

}  // namespace orange
