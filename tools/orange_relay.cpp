// A meeting place for games over the internet, see docs/multiplayer.md.
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "engine/net/Relay.h"

namespace {
volatile std::sig_atomic_t stop = 0;
}

int main(int argc, char** argv) {
    int port = orange::Relay::kPort;
    bool quiet = false;
    orange::Relay::Limits limits;
    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        if (std::strncmp(a, "--port=", 7) == 0) port = std::atoi(a + 7);
        else if (std::strncmp(a, "--connections=", 14) == 0) limits.connections = std::atoi(a + 14);
        else if (std::strncmp(a, "--each=", 7) == 0) limits.each = std::atoi(a + 7);
        else if (std::strncmp(a, "--rate=", 7) == 0) limits.rate = static_cast<std::size_t>(std::atoi(a + 7)) * 1024;
        else if (std::strcmp(a, "--quiet") == 0) quiet = true;
        else {
            std::printf(
                "orange_relay: lets people play together over the internet without opening a port at home\n"
                "  --port=N         where it listens, %d if you do not say\n"
                "  --connections=N  at most, %d if you do not say. A game takes two for each guest and one for the host\n"
                "  --each=N         from one address, %d if you do not say\n"
                "  --rate=N         KB per second that one connection may send, %zu if you do not say\n"
                "  --quiet          says nothing while it works\n"
                "Nobody's address or game is written down.\n",
                orange::Relay::kPort, limits.connections, limits.each, limits.rate / 1024);
            return std::strcmp(a, "--help") == 0 ? 0 : 2;
        }
    }
    if (port < 0 || port > 65535 || limits.connections < 1 || limits.each < 1 || limits.rate < 1024) {
        std::fprintf(stderr, "One of the numbers makes no sense\n");
        return 2;
    }
    std::signal(SIGINT, [](int) { stop = 1; });
    std::signal(SIGTERM, [](int) { stop = 1; });
    orange::Relay relay(limits);
    if (!relay.open(port)) {
        std::fprintf(stderr, "Cannot listen at port %d: %s\n", port, relay.trouble().c_str());
        return 1;
    }
    std::printf("Listening at port %d\n", relay.port());
    std::fflush(stdout);
    std::time_t told = std::time(nullptr);
    while (stop == 0) {
        relay.pump(1000);
        if (quiet || std::time(nullptr) - told < 60) continue;
        told = std::time(nullptr);
        std::printf("%d games, %d guests, %d connections, %.1f MB passed on\n", relay.rooms(), relay.pairs(), relay.connections(), static_cast<double>(relay.passed()) / 1048576);
        std::fflush(stdout);
    }
    return 0;
}
