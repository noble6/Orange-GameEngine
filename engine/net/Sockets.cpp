#include "engine/net/Sockets.h"

#ifdef _WIN32
#include <bcrypt.h>
#include <iphlpapi.h>
#include <mstcpip.h>
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#else
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/tcp.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/random.h>
#endif
#endif

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <system_error>
#include <thread>

namespace orange::net {
namespace {

#ifdef _WIN32
// Has to be called once before anything else.
void begin() {
    static const bool begun = [] {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    if (!begun) std::fputs("Windows gives no access to the network\n", stderr);
}
int last() { return WSAGetLastError(); }
bool later(int e) { return e == WSAEWOULDBLOCK; }
bool again(int e) { return e == WSAEINTR; }
constexpr int kQuiet = 0;
using Option = const char*;
#else
void begin() {}
int last() { return errno; }
bool later(int e) { return e == EAGAIN || e == EWOULDBLOCK; }
bool again(int e) { return e == EINTR; }
constexpr int kQuiet = MSG_NOSIGNAL;
using Option = const void*;
#endif

void set(int socket, int level, int name, int value) { setsockopt(socket, level, name, reinterpret_cast<Option>(&value), sizeof value); }

void prepare(int socket, bool stream) {
#ifdef _WIN32
    u_long on = 1;
    ioctlsocket(static_cast<SOCKET>(socket), FIONBIO, &on);
    SetHandleInformation(reinterpret_cast<HANDLE>(static_cast<SOCKET>(socket)), HANDLE_FLAG_INHERIT, 0);
    if (!stream) {
        // Otherwise an answer that could not be delivered is reported as an error of the next one.
        BOOL report = FALSE;
        DWORD size = 0;
        WSAIoctl(static_cast<SOCKET>(socket), SIO_UDP_CONNRESET, &report, sizeof report, nullptr, 0, &size, nullptr, nullptr);
    }
#else
    fcntl(socket, F_SETFL, fcntl(socket, F_GETFL, 0) | O_NONBLOCK);
    fcntl(socket, F_SETFD, FD_CLOEXEC);
#endif
    if (stream) set(socket, IPPROTO_TCP, TCP_NODELAY, 1);  // Input must not wait for more of it.
}

// What a call gave, in our own words.
template <typename Call>
long result(Call call) {
    while (true) {
        const long n = static_cast<long>(call());
        if (n >= 0) return n;
        const int e = last();
        if (again(e)) continue;
        return later(e) ? kLater : kBroken;
    }
}

}  // namespace

int open(int family, int type) {
    begin();
    const int s = static_cast<int>(::socket(family, type, 0));  // Handles of Windows fit as well.
    if (s < 0) return -1;
    prepare(s, type == SOCK_STREAM);
    return s;
}

void close(int socket) {
#ifdef _WIN32
    closesocket(static_cast<SOCKET>(socket));
#else
    ::close(socket);
#endif
}

int accept(int listener, sockaddr_in6* from) {
    sockaddr_in6 who{};
    socklen_t size = sizeof who;
    const int s = static_cast<int>(::accept(listener, reinterpret_cast<sockaddr*>(&who), &size));
    if (s < 0) return -1;
    if (from != nullptr) *from = who;
    prepare(s, true);
    return s;
}

int listen(int port, int waiting, int& bound, std::string& trouble) {
    const int s = open(AF_INET6, SOCK_STREAM);
    sockaddr_in6 at{};
    at.sin6_family = AF_INET6;
    at.sin6_addr = in6addr_any;
    at.sin6_port = htons(static_cast<std::uint16_t>(port));
    if (s >= 0) {
#ifdef _WIN32
        set(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);  // What the others call SO_REUSEADDR lets any program take the port away here.
#else
        set(s, SOL_SOCKET, SO_REUSEADDR, 1);
#endif
        set(s, IPPROTO_IPV6, IPV6_V6ONLY, 0);  // IPv4 as well.
    }
    if (s < 0 || ::bind(s, reinterpret_cast<sockaddr*>(&at), sizeof at) != 0 || ::listen(s, waiting) != 0) {
        trouble = std::system_category().message(last());
        if (s >= 0) close(s);
        return -1;
    }
    socklen_t size = sizeof at;
    getsockname(s, reinterpret_cast<sockaddr*>(&at), &size);
    bound = ntohs(at.sin6_port);
    return s;
}

bool connect(int socket, const sockaddr* to, std::size_t size) {
    if (::connect(socket, to, static_cast<socklen_t>(size)) == 0) return true;
#ifdef _WIN32
    return last() == WSAEWOULDBLOCK;
#else
    return last() == EINPROGRESS;
#endif
}

bool failed(int socket) {
    int error = 0;
    socklen_t size = sizeof error;
    return getsockopt(socket, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size) != 0 || error != 0;
}

long send(int socket, const void* data, std::size_t size) {
    return result([&] { return ::send(socket, static_cast<const char*>(data), static_cast<int>(std::min<std::size_t>(size, 1u << 30)), kQuiet); });
}

long receive(int socket, void* data, std::size_t size) {
    return result([&] { return ::recv(socket, static_cast<char*>(data), static_cast<int>(size), 0); });
}

long sendTo(int socket, const void* data, std::size_t size, const sockaddr_in& to) {
    return result([&] { return ::sendto(socket, static_cast<const char*>(data), static_cast<int>(size), kQuiet, reinterpret_cast<const sockaddr*>(&to), sizeof to); });
}

long receiveFrom(int socket, void* data, std::size_t size, sockaddr_in& from) {
    return result([&]() -> long {
        socklen_t length = sizeof from;
        const long n = static_cast<long>(::recvfrom(socket, static_cast<char*>(data), static_cast<int>(size), 0, reinterpret_cast<sockaddr*>(&from), &length));
#ifdef _WIN32
        if (n < 0 && last() == WSAEMSGSIZE) return static_cast<long>(size);  // Too long, and cut off without an error elsewhere.
#endif
        return n;
    });
}

int wait(pollfd* sockets, std::size_t count, int milliseconds) {
    if (count == 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
        return 0;
    }
#ifdef _WIN32
    return WSAPoll(sockets, static_cast<ULONG>(count), milliseconds);
#else
    return ::poll(sockets, static_cast<nfds_t>(count), milliseconds);
#endif
}

bool lookUp(const std::string& name, const std::string& port, addrinfo*& found) {
    begin();
    addrinfo hints{};
    hints.ai_socktype = SOCK_STREAM;
    return getaddrinfo(name.c_str(), port.c_str(), &hints, &found) == 0;
}

std::vector<std::uint32_t> broadcasts() {
    std::vector<std::uint32_t> out;
#ifdef _WIN32
    ULONG size = 16384;
    std::vector<std::uint8_t> space;
    ULONG error = ERROR_BUFFER_OVERFLOW;
    for (int i = 0; i < 4 && error == ERROR_BUFFER_OVERFLOW; ++i) {
        space.resize(size);
        error = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(space.data()), &size);
    }
    if (error != NO_ERROR) return out;
    for (const auto* a = reinterpret_cast<const IP_ADAPTER_ADDRESSES*>(space.data()); a != nullptr; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        for (const auto* u = a->FirstUnicastAddress; u != nullptr; u = u->Next) {
            const ULONG length = u->OnLinkPrefixLength;
            if (u->Address.lpSockaddr->sa_family != AF_INET || length == 0 || length > 30) continue;
            out.push_back(reinterpret_cast<const sockaddr_in*>(u->Address.lpSockaddr)->sin_addr.s_addr | htonl(0xFFFFFFFFu >> length));
        }
    }
#else
    ifaddrs* all = nullptr;
    if (getifaddrs(&all) != 0) return out;
    for (const ifaddrs* i = all; i != nullptr; i = i->ifa_next) {
        if (i->ifa_addr == nullptr || i->ifa_addr->sa_family != AF_INET || (i->ifa_flags & IFF_BROADCAST) == 0 || (i->ifa_flags & IFF_UP) == 0 || i->ifa_broadaddr == nullptr) continue;
        out.push_back(reinterpret_cast<const sockaddr_in*>(i->ifa_broadaddr)->sin_addr.s_addr);
    }
    freeifaddrs(all);
#endif
    return out;
}

void random(void* out, std::size_t size) {
#ifdef _WIN32
    const bool good = BCryptGenRandom(nullptr, static_cast<PUCHAR>(out), static_cast<ULONG>(size), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#else
    const bool good = getentropy(out, size) == 0;
#endif
    if (good) return;
    std::fputs("The system gives no random numbers, so nothing can be kept secret\n", stderr);  // Cannot go on with what others could guess.
    std::abort();
}

}  // namespace orange::net
