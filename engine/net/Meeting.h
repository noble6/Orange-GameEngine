#pragma once
// The side of a game that talks to a relay, see Relay.h. Nothing here waits for the network.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "engine/net/Finder.h"

namespace orange {

// "K7QF-92MX": the first half is the room at the relay. The second one is a part of the password that the relay never
// hears of, so it cannot get in between. A game that is in the list of the relay has OPEN there, as anybody may join.
struct MeetingCode {
    std::string room;
    std::string own;  // Empty for OPEN.
    static bool parse(const std::string& text, MeetingCode& out);  // False if it is something else, such as an address.
    std::string text() const { return room + "-" + (own.empty() ? "OPEN" : own); }
    std::string password(const std::string& chosen) const { return own.empty() ? chosen : own + " " + chosen; }
};

// A connection that is being made.
class Call {
public:
    explicit Call(const std::string& address);  // "relay.example.org" or "relay.example.org:PORT"
    ~Call();
    Call(const Call&) = delete;
    Call& operator=(const Call&) = delete;

    enum State { Calling, Open, Failed };
    State state();
    int again() const;  // Another socket to the same place, that is being connected. Or -1.
    int take();         // The socket, which now belongs to the caller.

    bool say(const std::string& text);  // False if it broke.
    bool hear(std::string& line);       // The next whole line, if there is one.
    bool broken() const { return broken_; }

private:
    struct Found;
    std::shared_ptr<Found> found_;
    std::size_t tries_ = 0;
    int socket_ = -1;
    bool open_ = false;
    bool broken_ = false;
    std::string in_, out_;
    double since_ = 0;
};

// The room of a host.
class Meeting {
public:
    Meeting(std::string relay, std::uint64_t content, bool listed, bool locked, std::string name);

    std::vector<std::pair<int, std::string>> pump(int players);  // Guests: a socket, and what to say there first.
    std::string code() const { return code_.room.empty() ? std::string() : code_.text(); }  // Empty until it has one.
    const MeetingCode& parts() const { return code_; }
    const std::string& trouble() const { return trouble_; }

private:
    std::string relay_, begin_;
    MeetingCode code_;
    std::string trouble_;
    std::unique_ptr<Call> call_;
    int players_ = 1;
    double told_ = 0, next_ = 0;
};

// The games that are in the list of a relay. Asks every three seconds while it is called.
class MeetingList {
public:
    const std::vector<FoundGame>& look(const std::string& relay, std::uint64_t content);

private:
    std::unique_ptr<Call> call_;
    std::vector<FoundGame> found_, next_;
    double asked_ = -10, heard_ = -10;
    bool said_ = false;
};

}  // namespace orange
