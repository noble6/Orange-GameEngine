#include "engine/net/Finder.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstring>

// Question: "ORANGE?1", the fingerprint of the files of the game, and zeros up to kSize.
// Answer:   "ORANGE!1", that fingerprint, number of the session, port, players (and 128 if it needs a password),
//           length of the name, name.
// The question is longer than any answer, so nobody can use a host to flood somebody else.
namespace orange {
namespace {

constexpr std::size_t kSize = 160;
constexpr std::size_t kName = 80;
constexpr char kAsks[] = "ORANGE?1";
constexpr char kSays[] = "ORANGE!1";

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

int open(int port) {
    const int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return -1;
    const int on = 1;
    fcntl(s, F_SETFL, O_NONBLOCK);
    fcntl(s, F_SETFD, FD_CLOEXEC);
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, &on, sizeof on);
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_addr.s_addr = htonl(INADDR_ANY);
    at.sin_port = htons(static_cast<std::uint16_t>(port));
    if (bind(s, reinterpret_cast<sockaddr*>(&at), sizeof at) == 0) return s;
    ::close(s);
    return -1;
}

}  // namespace

int Finder::listen(int port) { return open(port); }

void Finder::answer(int socket, std::uint64_t content, const FoundGame& game) {
    std::uint8_t in[kSize + 1];
    for (int i = 0; i < 16; ++i) {  // The rest waits for the next time.
        sockaddr_in from{};
        socklen_t size = sizeof from;
        const ssize_t n = recvfrom(socket, in, sizeof in, 0, reinterpret_cast<sockaddr*>(&from), &size);
        if (n < 0) return;
        if (n != static_cast<ssize_t>(kSize) || std::memcmp(in, kAsks, 8) != 0 || std::memcmp(in + 8, &content, 8) != 0) continue;
        std::uint8_t out[kSize]{};
        std::memcpy(out, kSays, 8);
        std::memcpy(out + 8, &content, 8);
        std::memcpy(out + 16, &game.id, 8);
        const std::uint16_t port = static_cast<std::uint16_t>(game.port);
        std::memcpy(out + 24, &port, 2);
        out[26] = static_cast<std::uint8_t>(game.players | (game.locked ? 0x80 : 0));
        std::size_t length = std::min(game.name.size(), kName);
        while (length > 0 && length < game.name.size() && (static_cast<unsigned char>(game.name[length]) & 0xC0) == 0x80) --length;  // Not in the middle of a letter.
        out[27] = static_cast<std::uint8_t>(length);
        std::memcpy(out + 28, game.name.data(), length);
        sendto(socket, out, 28 + length, MSG_NOSIGNAL, reinterpret_cast<const sockaddr*>(&from), size);
    }
}

void Finder::close() {
    if (socket_ >= 0) ::close(socket_);
    socket_ = -1;
    found_.clear();
    asked_ = -10;
}

const std::vector<FoundGame>& Finder::look(std::uint64_t content, const std::vector<int>& ports) {
    if (socket_ < 0 && (socket_ = open(0)) < 0) return found_;
    const double time = now();
    if (time - asked_ > 1) {
        asked_ = time;
        std::uint8_t out[kSize]{};
        std::memcpy(out, kAsks, 8);
        std::memcpy(out + 8, &content, 8);
        std::vector<in_addr_t> where{htonl(INADDR_LOOPBACK)};
        ifaddrs* all = nullptr;
        if (getifaddrs(&all) == 0) {
            for (const ifaddrs* i = all; i != nullptr; i = i->ifa_next) {
                if (i->ifa_addr == nullptr || i->ifa_addr->sa_family != AF_INET || (i->ifa_flags & IFF_BROADCAST) == 0 || (i->ifa_flags & IFF_UP) == 0 || i->ifa_broadaddr == nullptr) continue;
                where.push_back(reinterpret_cast<const sockaddr_in*>(i->ifa_broadaddr)->sin_addr.s_addr);
            }
            freeifaddrs(all);
        }
        for (const in_addr_t a : where) {
            for (const int port : ports) {
                sockaddr_in to{};
                to.sin_family = AF_INET;
                to.sin_addr.s_addr = a;
                to.sin_port = htons(static_cast<std::uint16_t>(port));
                sendto(socket_, out, sizeof out, MSG_NOSIGNAL, reinterpret_cast<const sockaddr*>(&to), sizeof to);
            }
        }
    }
    std::uint8_t in[kSize + 1];
    for (int i = 0; i < 64; ++i) {
        sockaddr_in from{};
        socklen_t size = sizeof from;
        const ssize_t n = recvfrom(socket_, in, sizeof in, 0, reinterpret_cast<sockaddr*>(&from), &size);
        if (n < 0) break;
        if (n < 28 || std::memcmp(in, kSays, 8) != 0 || std::memcmp(in + 8, &content, 8) != 0 || in[27] > kName || n != 28 + in[27]) continue;
        FoundGame g;
        std::memcpy(&g.id, in + 16, 8);
        std::uint16_t port = 0;
        std::memcpy(&port, in + 24, 2);
        g.port = port;
        g.players = in[26] & 0x7F;
        g.locked = (in[26] & 0x80) != 0;
        for (int c = 0; c < in[27]; ++c) {
            const char letter = static_cast<char>(in[28 + c]);
            if (static_cast<unsigned char>(letter) >= 32) g.name += letter;
        }
        char text[INET_ADDRSTRLEN]{};
        inet_ntop(AF_INET, &from.sin_addr, text, sizeof text);
        g.address = text;
        g.heard = time;
        const auto known = std::find_if(found_.begin(), found_.end(), [&](const FoundGame& f) { return f.id == g.id; });
        if (known == found_.end()) {
            if (found_.size() < 64) found_.push_back(std::move(g));
        } else {
            g.address = known->address;  // The first that answered.
            *known = std::move(g);
        }
    }
    std::erase_if(found_, [&](const FoundGame& f) { return time - f.heard > 3.5; });
    return found_;
}

}  // namespace orange
