#pragma once
// Games that run on other computers of the same local network. A call goes to everyone there, and hosts of the same
// game answer with a few words about it.

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace orange {

struct FoundGame {
    std::string name;
    std::string address;
    int port = 0;
    int players = 0;
    std::uint64_t id = 0;  // Of the session, as one host can be reached at several addresses.
    double heard = 0;
    bool locked = false;  // It needs a password.
    bool online = false;  // Found at a relay. The address is a code then.
};

class Finder {
public:
    Finder() = default;
    ~Finder() { close(); }
    Finder(const Finder&) = delete;
    Finder& operator=(const Finder&) = delete;

    // To be called all the time while the list is shown. Asks once a second, and forgets who does not answer any more.
    const std::vector<FoundGame>& look(std::uint64_t content, const std::vector<int>& ports);
    void close();

    // The side of the host.
    static int listen(int port);  // A socket, or -1. Hosting works without it as well.
    static void answer(int socket, std::uint64_t content, const FoundGame& game);

private:
    int socket_ = -1;
    double asked_ = -10;
    std::vector<FoundGame> found_;
};

}  // namespace orange
