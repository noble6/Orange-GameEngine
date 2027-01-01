#pragma once
// A meeting place for games over the internet, for a server that everybody can reach. Hosts and guests both call it,
// so nobody has to open a port at home, and it passes on what they say to each other. That is encrypted, and it has no
// key. It needs nothing else of the engine.
//
// Every connection begins with one line of text:
//   ORANGE 1 HOST content listed locked players name    opens a room, and stays. Answer: ROOM code
//   ORANGE 1 JOIN room                                  waits for the host. Answer: OK, and then the host speaks, or NO why
//   ORANGE 1 ACCEPT token                               of a host, for somebody who waits. Answer: OK, and then the guest speaks
//   ORANGE 1 LIST content                               Answer: lines of GAME room locked players name, and END
// A host gets a line "GUEST token" for each one that wants to join. It says "PLAYERS number" when that changes, and
// both say "." now and then. content is the fingerprint of the files of the game, and names are in hexadecimal.

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace orange {

class Relay {
public:
    static constexpr int kPort = 27651;
    static constexpr std::size_t kRoomCode = 4;
    static constexpr char kLetters[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";  // None that look alike.

    struct Limits {
        int connections = 4000;
        int each = 64;       // Connections from one address.
        int asks = 120;      // Calls for a room or a list from one address in a minute.
        std::size_t rate = 512 * 1024;  // Bytes per second that one connection may send, on average.
    };

    Relay();
    explicit Relay(const Limits& limits);
    ~Relay();
    Relay(const Relay&) = delete;
    Relay& operator=(const Relay&) = delete;

    bool open(int port);  // 0 for any that is free.
    int port() const { return port_; }
    void pump(int milliseconds);  // Waits so long at most for something to do.

    int rooms() const { return static_cast<int>(rooms_.size()); }
    int connections() const { return static_cast<int>(lines_.size()); }
    int pairs() const;
    std::uint64_t passed() const { return passed_; }  // Bytes.
    const std::string& trouble() const { return trouble_; }

private:
    struct Line;
    struct Room {
        Line* host = nullptr;
        std::string content, name;
        bool listed = false, locked = false;
        int players = 1;
    };
    struct Caller {
        int lines = 0;
        int asks = 0;
        double since = 0;
    };
    void said(Line& line);
    void begin(Line& line, const std::string& text);
    void refuse(Line& line, const char* why);
    void pass(Line& line);
    bool flush(Line& line);
    void drop(Line& line);
    bool mayAsk(Line& line);

    Limits limits_;
    int listener_ = -1;
    int port_ = 0;
    std::vector<std::unique_ptr<Line>> lines_;
    std::map<std::string, Room> rooms_;
    std::map<std::string, Line*> waiting_;  // Guests, by token.
    std::map<std::string, Caller> callers_;
    std::uint64_t passed_ = 0;
    std::string trouble_;
};

}  // namespace orange
