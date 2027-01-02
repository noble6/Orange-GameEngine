#include "engine/net/Relay.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <sstream>

#include "engine/net/Sockets.h"

namespace orange {
namespace {

constexpr std::size_t kLine = 512;          // No line is longer.
constexpr std::size_t kFull = 256 * 1024;   // So much waits for the other side before its partner has to wait.
constexpr double kBegin = 10;               // Seconds to say what one wants, and for a host to answer a guest.
constexpr double kSilence = 30;
constexpr double kFarewell = 5;             // To get the last words out.

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

std::string random(std::size_t length) {
    std::string out(length, 0);
    net::random(out.data(), length);  // Tokens that can be guessed would be worse.
    for (char& c : out) c = Relay::kLetters[static_cast<unsigned char>(c) % 32];
    return out;
}

// Who calls. One household has a whole block of the newer addresses.
std::string nameOf(const sockaddr_in6& from) {
    static constexpr std::uint8_t kOld[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    const auto* raw = reinterpret_cast<const char*>(&from.sin6_addr);
    return std::memcmp(raw, kOld, 12) == 0 ? std::string(raw + 12, 4) : std::string(raw, 8);
}

bool plain(const std::string& text, std::size_t most, const char* letters) { return !text.empty() && text.size() <= most && text.find_first_not_of(letters) == std::string::npos; }

}  // namespace

struct Relay::Line {
    enum Kind { New, Host, Waiting, Pair, Leaving } kind = New;
    int socket = -1;
    std::string from;
    std::string in, out;
    std::string room, token;
    Line* other = nullptr;
    double born = 0, heard = 0, told = 0;
    double budget = 0, counted = 0;  // Bytes that it may still send.
    bool gone = false;
};

Relay::Relay() = default;
Relay::Relay(const Limits& limits) : limits_(limits) {}

Relay::~Relay() {
    for (const auto& l : lines_) net::close(l->socket);
    if (listener_ >= 0) net::close(listener_);
}

bool Relay::open(int port) {
    listener_ = net::listen(port, 64, port_, trouble_);
    return listener_ >= 0;
}

int Relay::pairs() const {
    return static_cast<int>(std::count_if(lines_.begin(), lines_.end(), [](const auto& l) { return l->kind == Line::Pair; })) / 2;
}

bool Relay::mayAsk(Line& line) {
    Caller& c = callers_[line.from];
    if (now() - c.since > 60) c.since = now(), c.asks = 0;
    return ++c.asks <= limits_.asks;
}

void Relay::refuse(Line& line, const char* why) {
    line.out += std::string("NO ") + why + "\n";
    line.kind = Line::Leaving;
    line.born = now();
}

// The first line of somebody.
void Relay::begin(Line& line, const std::string& text) {
    std::istringstream words(text);
    std::string engine, version, what, a, b, c, d, e;
    words >> engine >> version >> what >> a >> b >> c >> d >> e;
    static constexpr char kHex[] = "0123456789abcdef-";
    if (engine != "ORANGE") line.gone = true;
    else if (version != "1") refuse(line, "the relay speaks another version");
    else if (what != "ACCEPT" && !mayAsk(line)) refuse(line, "too many calls, try again in a minute");
    else if (what == "HOST" && plain(a, 40, kHex) && plain(b, 1, "01") && plain(c, 1, "01") && plain(d, 2, "0123456789") && (e.empty() || plain(e, 200, kHex))) {
        // One with a number in it, so that it does not read like the name of a computer.
        do line.room = random(kRoomCode);
        while (rooms_.count(line.room) != 0 || line.room.find_first_of("23456789") == std::string::npos);
        rooms_[line.room] = Room{&line, a, e, b == "1", c == "1", std::atoi(d.c_str())};
        line.kind = Line::Host;
        line.out += "ROOM " + line.room + "\n";
    } else if (what == "JOIN") {
        const auto room = rooms_.find(a);
        if (room == rooms_.end()) return refuse(line, "there is no game with this code");
        line.token = random(26);
        waiting_[line.token] = &line;
        line.kind = Line::Waiting;
        line.born = now();
        room->second.host->out += "GUEST " + line.token + "\n";
        flush(*room->second.host);
    } else if (what == "ACCEPT") {
        const auto guest = waiting_.find(a);
        if (guest == waiting_.end()) return refuse(line, "nobody waits for this");
        Line& other = *guest->second;
        waiting_.erase(guest);
        line.other = &other;
        other.other = &line;
        line.kind = other.kind = Line::Pair;
        line.out += "OK\n";
        other.out += "OK\n";
        pass(line);
        pass(other);
    } else if (what == "LIST" && plain(a, 40, kHex)) {
        int count = 0;
        for (const auto& [code, room] : rooms_) {
            if (!room.listed || room.content != a || ++count > 100) continue;
            line.out += "GAME " + code + (room.locked ? " 1 " : " 0 ") + std::to_string(room.players) + " " + room.name + "\n";
        }
        line.out += "END\n";
        line.kind = Line::Leaving;
        line.born = now();
    } else {
        refuse(line, "this is no question that the relay knows");
    }
}

// What came in goes to the other one.
void Relay::pass(Line& line) {
    if (line.kind != Line::Pair || line.other == nullptr || line.in.empty()) return;
    passed_ += line.in.size();
    line.other->out += line.in;
    line.in.clear();
    flush(*line.other);
}

void Relay::said(Line& line) {
    while (line.kind == Line::New || line.kind == Line::Host) {
        const std::size_t end = line.in.find('\n');
        if (end == std::string::npos || end > kLine) {
            if (line.in.size() > kLine) line.gone = true;
            return;
        }
        const std::string text = line.in.substr(0, end);
        line.in.erase(0, end + 1);
        if (line.kind == Line::New) begin(line, text);
        else if (text.starts_with("PLAYERS ")) rooms_[line.room].players = std::clamp(std::atoi(text.c_str() + 8), 0, 99);
        else if (text != ".") line.gone = true;
        if (line.gone) return;
    }
    if (line.kind == Line::Leaving) line.in.clear();
    else pass(line);
}

bool Relay::flush(Line& line) {
    std::size_t done = 0;
    while (done < line.out.size()) {
        const long n = net::send(line.socket, line.out.data() + done, line.out.size() - done);
        if (n == net::kBroken) line.gone = true;
        if (n <= 0) break;
        done += static_cast<std::size_t>(n);
    }
    line.out.erase(0, done);
    return line.out.empty();
}

// Forgets everything about somebody who is gone. Who spoke with them still gets the last words.
void Relay::drop(Line& line) {
    if (line.kind == Line::Host) rooms_.erase(line.room);
    if (line.kind == Line::Waiting) waiting_.erase(line.token);
    if (line.other != nullptr) {
        line.other->other = nullptr;
        line.other->kind = Line::Leaving;
        line.other->born = now();
    }
    if (const auto c = callers_.find(line.from); c != callers_.end()) --c->second.lines;
    net::close(line.socket);
}

void Relay::pump(int milliseconds) {
    if (listener_ < 0) return;
    const double began = now();
    std::vector<pollfd> wait;
    const auto watch = [&](int socket, int events) {
        pollfd one{};
        one.fd = socket;
        one.events = static_cast<short>(events);
        wait.push_back(one);
    };
    watch(listener_, POLLIN);
    for (const auto& l : lines_) {
        l->budget = std::min(l->budget + (began - l->counted) * static_cast<double>(limits_.rate), static_cast<double>(limits_.rate) * 4);
        l->counted = began;
        // Nothing more is taken in while the other side cannot follow, or from who sends more than is fair.
        const bool room = (l->other == nullptr || l->other->out.size() < kFull) && l->in.size() < kFull && l->budget > 0;
        watch(l->socket, (room ? POLLIN : 0) | (l->out.empty() ? 0 : POLLOUT));
        if (!room) milliseconds = std::min(milliseconds, 20);
    }
    net::wait(wait.data(), wait.size(), milliseconds);
    const double time = now();
    for (std::size_t i = 1; i < wait.size(); ++i) {
        Line& l = *lines_[i - 1];
        if (l.gone) continue;
        if ((wait[i].revents & POLLOUT) != 0) flush(l);
        if ((wait[i].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            char part[16384];
            for (int k = 0; k < 4; ++k) {
                const long n = net::receive(l.socket, part, sizeof part);
                if (n > 0) {
                    l.in.append(part, static_cast<std::size_t>(n));
                    l.budget -= static_cast<double>(n);
                    l.heard = time;
                    continue;
                }
                if (n != net::kLater) l.gone = true;
                break;
            }
            said(l);  // Also the last words of somebody.
        }
    }
    for (const auto& held : lines_) {
        Line& l = *held;
        if (l.kind == Line::New && time - l.born > kBegin) l.gone = true;
        if (l.kind == Line::Waiting && time - l.born > kBegin) waiting_.erase(l.token), refuse(l, "the host does not answer");
        if ((l.kind == Line::Host || l.kind == Line::Pair) && time - l.heard > kSilence) l.gone = true;
        if (l.kind == Line::Leaving && ((l.out.empty() && l.other == nullptr) || time - l.born > kFarewell)) l.gone = true;
        if (l.kind == Line::Host && time - l.told > 5) l.out += ".\n", l.told = time;
        if (!l.gone && !l.out.empty()) flush(l);
        if (l.kind == Line::Leaving && l.out.empty()) l.gone = true;
    }
    for (const auto& l : lines_) {
        if (l->gone) drop(*l);
    }
    std::erase_if(lines_, [](const auto& l) { return l->gone; });
    std::erase_if(callers_, [&](const auto& c) { return c.second.lines <= 0 && time - c.second.since > 60; });

    if ((wait[0].revents & POLLIN) == 0) return;
    for (int i = 0; i < 64; ++i) {
        sockaddr_in6 from{};
        const int s = net::accept(listener_, &from);
        if (s < 0) break;
        const std::string name = nameOf(from);
        Caller& c = callers_[name];
        if (static_cast<int>(lines_.size()) >= limits_.connections || c.lines >= limits_.each) {
            net::close(s);
            continue;
        }
        ++c.lines;
        auto l = std::make_unique<Line>();
        l->socket = s;
        l->from = name;
        l->born = l->heard = l->counted = l->told = time;
        l->budget = static_cast<double>(limits_.rate) * 4;
        lines_.push_back(std::move(l));
    }
}

}  // namespace orange
