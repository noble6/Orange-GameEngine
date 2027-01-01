#include "engine/net/Meeting.h"

#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/random.h>
#endif

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <thread>
#include <utility>

#include "engine/core/Log.h"
#include "engine/net/Relay.h"

namespace orange {
namespace {

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

std::string hex(std::uint64_t v) {
    char out[17];
    std::snprintf(out, sizeof out, "%016llx", static_cast<unsigned long long>(v));
    return out;
}

std::string hex(const std::string& text) {
    std::string out;
    for (const char c : text) {
        char two[3];
        std::snprintf(two, sizeof two, "%02x", static_cast<unsigned>(static_cast<unsigned char>(c)));
        out += two;
    }
    return out;
}

std::string unhex(const std::string& text) {
    std::string out;
    for (std::size_t i = 0; i + 1 < text.size(); i += 2) {
        const char c = static_cast<char>(std::strtoul(text.substr(i, 2).c_str(), nullptr, 16));
        if (static_cast<unsigned char>(c) >= 32) out += c;
    }
    return out;
}

}  // namespace

bool MeetingCode::parse(const std::string& text, MeetingCode& out) {
    std::string t;
    for (const char c : text) {
        if (c == '-' || c == ' ') continue;
        t += c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c;
    }
    if (t.size() != Relay::kRoomCode * 2) return false;
    const std::string room = t.substr(0, Relay::kRoomCode), own = t.substr(Relay::kRoomCode);
    const auto good = [](const std::string& s) { return s.find_first_not_of(Relay::kLetters) == std::string::npos; };
    if (!good(room) || room.find_first_of("23456789") == std::string::npos || (own != "OPEN" && !good(own))) return false;
    out = {room, own == "OPEN" ? std::string() : own};
    return true;
}

// ---- A connection -----------------------------------------------------------------------------------------

struct Call::Found {
    struct Address {
        sockaddr_storage at{};
        socklen_t size = 0;
    };
    std::vector<Address> all;
    std::atomic<bool> done{false};
};

Call::Call(const std::string& address) : found_(std::make_shared<Found>()), since_(now()) {
    std::string name = address, port = std::to_string(Relay::kPort);
    const std::size_t bracket = address.find(']'), colon = address.rfind(':');
    if (bracket != std::string::npos ? colon == bracket + 1 : (colon != std::string::npos && address.find(':') == colon)) {
        port = address.substr(colon + 1);
        name.resize(colon);
    }
    if (name.size() > 2 && name.front() == '[' && name.back() == ']') name = name.substr(1, name.size() - 2);
    // Looking up a name can take seconds, and nothing can stop it. So it gets a thread that nobody waits for.
    std::thread([found = found_, name, port] {
        addrinfo hints{};
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* list = nullptr;
        if (getaddrinfo(name.c_str(), port.c_str(), &hints, &list) == 0) {
            for (const addrinfo* a = list; a != nullptr && found->all.size() < 8; a = a->ai_next) {
                Found::Address one;
                if (a->ai_addrlen > sizeof one.at) continue;
                std::memcpy(&one.at, a->ai_addr, a->ai_addrlen);
                one.size = a->ai_addrlen;
                found->all.push_back(one);
            }
            freeaddrinfo(list);
        }
        found->done = true;
    }).detach();
}

Call::~Call() {
    if (socket_ >= 0) ::close(socket_);
}

static int connecting(const sockaddr_storage& at, socklen_t size) {
    const int s = socket(at.ss_family, SOCK_STREAM, 0);
    if (s < 0) return -1;
    const int on = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
    fcntl(s, F_SETFL, O_NONBLOCK);
    fcntl(s, F_SETFD, FD_CLOEXEC);
    if (connect(s, reinterpret_cast<const sockaddr*>(&at), size) == 0 || errno == EINPROGRESS) return s;
    ::close(s);
    return -1;
}

Call::State Call::state() {
    if (broken_) return Failed;
    if (open_) return Open;
    if (!found_->done) return now() - since_ > 10 ? Failed : Calling;
    while (true) {
        if (socket_ >= 0) {
            pollfd wait{socket_, POLLOUT, 0};
            int error = 0;
            socklen_t size = sizeof error;
            if (poll(&wait, 1, 0) == 0) {
                if (now() - since_ < 4) return Calling;
            } else if (getsockopt(socket_, SOL_SOCKET, SO_ERROR, &error, &size) == 0 && error == 0) {
                open_ = true;
                return Open;
            }
            ::close(socket_);
            socket_ = -1;
        }
        if (tries_ >= found_->all.size()) {
            broken_ = true;
            return Failed;
        }
        const Found::Address& a = found_->all[tries_++];
        socket_ = connecting(a.at, a.size);
        since_ = now();
    }
}

int Call::again() const { return open_ && tries_ > 0 ? connecting(found_->all[tries_ - 1].at, found_->all[tries_ - 1].size) : -1; }

int Call::take() {
    broken_ = true;
    return std::exchange(socket_, -1);
}

bool Call::say(const std::string& text) {
    out_ += text;
    while (!out_.empty() && !broken_) {
        const ssize_t n = ::send(socket_, out_.data(), out_.size(), MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) broken_ = true;
        if (n <= 0) break;
        out_.erase(0, static_cast<std::size_t>(n));
    }
    return !broken_;
}

bool Call::hear(std::string& line) {
    char part[2048];
    while (!broken_ && in_.size() < 65536) {
        const ssize_t n = recv(socket_, part, sizeof part, 0);
        if (n > 0) {
            in_.append(part, static_cast<std::size_t>(n));
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) broken_ = true;
        break;
    }
    const std::size_t end = in_.find('\n');
    if (end == std::string::npos) {
        if (in_.size() > 4096) broken_ = true;
        return false;
    }
    line = in_.substr(0, end);
    in_.erase(0, end + 1);
    return true;
}

// ---- The room of a host -----------------------------------------------------------------------------------

Meeting::Meeting(std::string relay, std::uint64_t content, bool listed, bool locked, std::string name) : relay_(std::move(relay)) {
    if (!listed) {
        std::uint8_t raw[Relay::kRoomCode];
        if (getentropy(raw, sizeof raw) != 0) std::abort();
        for (const std::uint8_t r : raw) code_.own += Relay::kLetters[r % 32];
    }
    if (name.size() > 80) name.resize(80);
    // The relay learns no name of a game that it does not show to others.
    begin_ = "ORANGE 1 HOST " + hex(content) + (listed ? " 1" : " 0") + (locked ? " 1 " : " 0 ") + "1 " + (listed ? hex(name) : std::string()) + "\n";
    call_ = std::make_unique<Call>(relay_);
}

std::vector<std::pair<int, std::string>> Meeting::pump(int players) {
    std::vector<std::pair<int, std::string>> guests;
    const double time = now();
    if (call_ == nullptr) {
        if (time < next_) return guests;
        call_ = std::make_unique<Call>(relay_);
    }
    const Call::State state = call_->state();
    if (state == Call::Calling) return guests;
    if (state == Call::Open) {
        if (!begin_.empty() && code_.room.empty() && told_ == 0) {
            call_->say(begin_);
            told_ = time;
            players_ = 1;
        }
        std::string line;
        while (call_->hear(line)) {
            if (line.starts_with("ROOM ") && line.size() == 5 + Relay::kRoomCode) {
                code_.room = line.substr(5);
                trouble_.clear();
                ORANGE_INFO("Others can join with the code %s", code_.text().c_str());
            } else if (line.starts_with("GUEST ") && line.size() < 64) {
                if (const int s = call_->again(); s >= 0) guests.emplace_back(s, "ORANGE 1 ACCEPT " + line.substr(6) + "\n");
            } else if (line.starts_with("NO ")) {
                trouble_ = line.substr(3);
            }
        }
        if (!code_.room.empty() && (players != players_ || time - told_ > 5)) {
            call_->say(players != players_ ? "PLAYERS " + std::to_string(players) + "\n" : std::string(".\n"));
            players_ = players;
            told_ = time;
        }
        if (!call_->broken()) return guests;
    }
    // The next room has another code.
    if (trouble_.empty()) trouble_ = code_.room.empty() ? "the relay does not answer" : "the connection to the relay broke";
    ORANGE_WARN("Nobody can join over the internet for now: %s", trouble_.c_str());
    call_.reset();
    code_.room.clear();
    told_ = 0;
    next_ = time + 15;
    return guests;
}

// ---- The list ---------------------------------------------------------------------------------------------

const std::vector<FoundGame>& MeetingList::look(const std::string& relay, std::uint64_t content) {
    const double time = now();
    if (call_ == nullptr && time - asked_ > 3) {
        call_ = std::make_unique<Call>(relay);
        asked_ = time;
        said_ = false;
        next_.clear();
    }
    if (time - heard_ > 12) found_.clear();
    if (call_ == nullptr) return found_;
    const Call::State state = call_->state();
    if (state == Call::Open) {
        if (!std::exchange(said_, true)) call_->say("ORANGE 1 LIST " + hex(content) + "\n");
        std::string line;
        while (call_ != nullptr && call_->hear(line)) {
            std::istringstream words(line);
            std::string what, room, locked, name;
            int players = 0;
            words >> what >> room >> locked >> players >> name;
            if (what == "GAME" && next_.size() < 100) {
                MeetingCode code;
                if (!MeetingCode::parse(room + "OPEN", code)) continue;
                FoundGame g;
                g.name = unhex(name);
                g.address = code.text();
                g.players = std::clamp(players, 0, 99);
                g.locked = locked == "1";
                g.online = true;
                g.heard = time;
                next_.push_back(std::move(g));
            } else if (what == "END") {
                found_ = std::move(next_);
                heard_ = time;
                call_.reset();
            }
        }
    }
    if (call_ != nullptr && (call_->broken() || state == Call::Failed || time - asked_ > 10)) call_.reset();
    return found_;
}

}  // namespace orange
