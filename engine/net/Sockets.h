#pragma once

// The connections of the system, the same on Windows as everywhere else. Only for the sources in this folder and for
// tests: what Windows brings along defines a lot of names.

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#undef near
#undef far
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#endif

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace orange::net {

// A socket that never waits and that programs started later do not inherit, or -1.
int open(int family, int type);
void close(int socket);
int accept(int listener, sockaddr_in6* from = nullptr);

// Listens at a port for both kinds of addresses, 0 for any that is free. Gives the port, or -1 and the reason.
int listen(int port, int waiting, int& bound, std::string& trouble);

// Whether it is connected or about to be. Then wait for it to be writable, and ask failed().
bool connect(int socket, const sockaddr* to, std::size_t size);
bool failed(int socket);

// Bytes, 0 if the other side is gone, kLater if nothing goes right now, kBroken.
constexpr long kLater = -1, kBroken = -2;
long send(int socket, const void* data, std::size_t size);
long receive(int socket, void* data, std::size_t size);
long sendTo(int socket, const void* data, std::size_t size, const sockaddr_in& to);
long receiveFrom(int socket, void* data, std::size_t size, sockaddr_in& from);

int wait(pollfd* sockets, std::size_t count, int milliseconds);
bool lookUp(const std::string& name, const std::string& port, addrinfo*& found);  // Free with freeaddrinfo.
std::vector<std::uint32_t> broadcasts();  // Of every network this computer is in, as they are sent.

// Numbers that nobody can guess. Ends the program if the system has none, as nothing could be kept secret then.
void random(void* out, std::size_t size);

}  // namespace orange::net
