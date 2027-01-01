#include "engine/net/Session.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <utility>

#include "engine/assets/ImportCache.h"
#include "engine/core/Log.h"
#include "engine/net/Finder.h"
#include "engine/runtime/World.h"
#include "engine/runtime/WorldState.h"

// Messages: length (4 bytes), type (1 byte), content. Numbers are little endian, as on every machine this runs on.
// First, both ways: S the version and a number, which the keys are made from. Everything after that is sealed: length,
// 16 bytes that prove where it comes from, type and content.
// Guest to host:  H hello (JSON), R has caught up, I tick and changed input, C tick and fingerprint
// Both ways:      K still here
// Host to guest:  W welcome (JSON), Y its number, D how many ticks early its input comes, B the input of everyone for the next tick, X why it cannot stay
// Content of B:   tick, count, count times {what, number, [actions as length and JSON]}, count, count times {number, runs}
namespace orange {
namespace {

constexpr int kProtocol = 4;
constexpr std::size_t kFromGuest = 1u << 16;  // No message of a guest is longer.
constexpr std::size_t kFromHost = 1u << 28;
constexpr std::uint32_t kCompareEvery = 60;
constexpr std::uint32_t kReportEvery = 30;
constexpr double kPatience = 10;  // Seconds without a word until somebody is given up.
constexpr double kRefusal = 1;    // Seconds from a wrong password until the next try, whoever it comes from.
constexpr std::uint8_t kJoins = 1;
constexpr std::uint8_t kLeaves = 2;

double now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

template <class T>
void put(std::vector<std::uint8_t>& out, T v) {
    const auto* raw = reinterpret_cast<const std::uint8_t*>(&v);
    out.insert(out.end(), raw, raw + sizeof v);
}

template <class T>
bool get(const std::vector<std::uint8_t>& in, std::size_t& at, T& v) {
    if (in.size() - at < sizeof v) return false;
    std::memcpy(&v, in.data() + at, sizeof v);
    at += sizeof v;
    return true;
}

std::vector<std::uint8_t> pack(const Json& j) {
    const std::string text = j.dump(-1, ' ', false, Json::error_handler_t::replace);
    return {text.begin(), text.end()};
}

Json unpack(const std::vector<std::uint8_t>& bytes) { return Json::parse(bytes.begin(), bytes.end(), nullptr, false); }

std::string textOf(const Json& j, const char* key) {
    const auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

void prepare(int socket) {
    const int on = 1;
    setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);  // Input must not wait for more of it.
    fcntl(socket, F_SETFL, fcntl(socket, F_GETFL, 0) | O_NONBLOCK);
    fcntl(socket, F_SETFD, FD_CLOEXEC);
}

// The input of a player: what is pressed, the shape of the picture, and where that player sees the others from the own
// place: for each number whether, and three numbers in steps of 1/64 m.
constexpr std::size_t kOthers = 8;
constexpr std::size_t kSeen = kOthers * 7;
static_assert(kOthers == Session::kMaxPlayers);
constexpr float kFine = 64;

std::size_t stateSize() { return Input().state().size() + sizeof(float) + kSeen; }

void begin(World& world, const Json& start) {
    world.stopPlay();
    world.saves.values = start.value("saves", Json::object());
    world.players.clear();
    world.addPlayer(1, start.value("actions", Json::object()));
    world.startPlay(start.value("seed", 1234u));
}

// As the next tick would find it if nothing else is touched.
std::vector<std::uint8_t> goesOn(const std::vector<std::uint8_t>& state) {
    Input input;
    input.setState(state);
    input.endTick();
    std::vector<std::uint8_t> out = input.state();
    out.insert(out.end(), state.end() - sizeof(float) - kSeen, state.end());  // The shape of the picture, and the rest.
    return out;
}

}  // namespace

Session::Session() = default;
Session::~Session() { close(); }

// Everything that decides what happens. Pictures and sounds may differ.
std::uint64_t Session::contentOf(const World& world) {
    std::vector<std::filesystem::path> files;
    std::error_code ec;
    const std::filesystem::path root = world.assets.root();
    for (std::filesystem::recursive_directory_iterator it(root, std::filesystem::directory_options::skip_permission_denied, ec), last; !ec && it != last; it.increment(ec)) {
        // An exported game lies in the folder that it was made from.
        const std::string name = it->path().filename().string();
        if (name.starts_with('.') || (it.depth() == 0 && (name == "build" || name == "recordings"))) {
            if (it->is_directory(ec)) it.disable_recursion_pending();
            continue;
        }
        static const char* const kinds[] = {".lua", ".flow", ".prefab", ".scene", ".anim", ".glb", ".gltf", ".bin", ".obj", ".terrain", ".seq", ".sequence", ".mat", ".shape"};
        const std::string kind = it->path().extension().string();
        if (it->is_regular_file(ec) && std::any_of(std::begin(kinds), std::end(kinds), [&](const char* k) { return kind == k; })) files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());
    std::uint64_t hash = kProtocol;
    for (const std::filesystem::path& file : files) {
        const std::string name = std::filesystem::relative(file, root, ec).generic_string();
        std::ifstream in(file, std::ios::binary);
        const std::string content{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        hash = ImportCache::hash(name.data(), name.size(), hash);
        hash = ImportCache::hash(content.data(), content.size(), hash);
    }
    return hash;
}

bool Session::host(World& world, int port, unsigned seed, int delay) {
    close();
    trouble_.clear();
    if (world.scene.pool<PlayerEntity>().size() == 0) {
        trouble_ = "no entity in the scene has a Player component";
        ORANGE_ERROR("Cannot host: %s", trouble_.c_str());
        return false;
    }
    listener_ = socket(AF_INET6, SOCK_STREAM, 0);
    const int on = 1;
    const int off = 0;
    sockaddr_in6 at{};
    at.sin6_family = AF_INET6;
    at.sin6_addr = in6addr_any;
    at.sin6_port = htons(static_cast<std::uint16_t>(port));
    if (listener_ >= 0) {
        setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
        setsockopt(listener_, IPPROTO_IPV6, IPV6_V6ONLY, &off, sizeof off);  // IPv4 as well.
    }
    if (listener_ < 0 || bind(listener_, reinterpret_cast<sockaddr*>(&at), sizeof at) != 0 || listen(listener_, 8) != 0) {
        trouble_ = std::string("port ") + std::to_string(port) + ": " + std::strerror(errno);
        ORANGE_ERROR("Cannot host: %s", trouble_.c_str());
        close();
        return false;
    }
    socklen_t size = sizeof at;
    getsockname(listener_, reinterpret_cast<sockaddr*>(&at), &size);
    port_ = ntohs(at.sin6_port);
    prepare(listener_);
    answers_ = Finder::listen(port_);
    id_ = std::random_device{}() | static_cast<std::uint64_t>(std::random_device{}()) << 32;
    delay_ = std::clamp(delay, 1, 30);
    content_ = contentOf(world);
    start_ = Json{{"scene", world.scene.save()}, {"seed", seed}, {"saves", world.saves.values}, {"actions", world.input.saveActions()}};
    world.scene.load(start_["scene"]);
    tick_ = 0;
    members_[1] = Member{0, Bytes(stateSize(), 0)};
    active_ = true;
    world.localPlayer = 1;
    world.session = this;
    begin(world, start_);
    ORANGE_INFO("Others can join at port %d", port_);
    if (online != Offline && relay.empty()) ORANGE_WARN("The project names no relay, so nobody can join over the internet");
    if (online != Offline && !relay.empty()) meeting_ = std::make_unique<Meeting>(relay, content_, online == Listed, !password.empty(), title);
    return true;
}

bool Session::join(World& world, const std::string& address, int port, double seconds) {
    close();
    trouble_.clear();
    const auto fail = [&](const std::string& why) {
        trouble_ = why;
        ORANGE_ERROR("Cannot join %s: %s", address.c_str(), why.c_str());
        close();
        return false;
    };
    content_ = contentOf(world);
    auto link = std::make_unique<Link>();
    MeetingCode code;
    const bool coded = !relay.empty() && MeetingCode::parse(address, code);
    addrinfo hints{};
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* found = nullptr;
    if (coded) {
        Call call(relay);
        for (const double started = now(); call.state() == Call::Calling && now() - started < seconds;) poll(nullptr, 0, 5);
        if (call.state() != Call::Open) return fail("the relay does not answer");
        const std::string room = "ORANGE 1 JOIN " + code.room + "\n";
        link->socket = call.take();
        link->out.assign(room.begin(), room.end());
        link->called = true;
        code_ = code.text();
    } else if (getaddrinfo(address.c_str(), std::to_string(port).c_str(), &hints, &found) != 0) {
        return fail("there is no such address");
    }
    for (const addrinfo* a = found; a != nullptr && link->socket < 0; a = a->ai_next) {
        const int s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (s < 0) continue;
        prepare(s);
        bool good = connect(s, a->ai_addr, a->ai_addrlen) == 0;
        if (!good && errno == EINPROGRESS) {
            pollfd wait{s, POLLOUT, 0};
            int error = 0;
            socklen_t size = sizeof error;
            good = poll(&wait, 1, static_cast<int>(seconds * 1000)) == 1 && getsockopt(s, SOL_SOCKET, SO_ERROR, &error, &size) == 0 && error == 0;
        }
        if (good) link->socket = s;
        else ::close(s);
    }
    if (found != nullptr) freeaddrinfo(found);
    if (link->socket < 0) return fail("nobody answers");
    links_.push_back(std::move(link));
    Link& host = *links_.back();
    host.secret = std::make_unique<Secret>(false, coded ? code.password(password) : password);
    Bytes first{static_cast<std::uint8_t>(kProtocol)};
    first.insert(first.end(), host.secret->hello().begin(), host.secret->hello().end());
    send(host, 'S', first);
    world.saves.setAside();  // What the host has saved counts, and stays with the host.
    world.session = this;
    for (const double started = now(); !active_;) {
        pollfd wait{host.socket, POLLIN, 0};
        flush(host);
        poll(&wait, 1, 20);
        const bool open = receive(host);
        char type = 0;
        Bytes payload;
        while (!active_ && trouble_.empty() && nextMessage(host, type, payload)) fromHost(world, type, payload);
        if (!active_ && trouble_.empty()) trouble_ = host.gone;
        if (!active_ && (!trouble_.empty() || !open || now() - started > seconds)) {
            world.session = nullptr;
            world.saves.giveBack();
            return fail(!trouble_.empty() ? trouble_ : (open ? "the host does not answer" : "the connection was closed"));
        }
    }
    return true;
}

void Session::close() {
    for (const std::unique_ptr<Link>& l : links_) {
        if (l->socket >= 0) ::close(l->socket);
    }
    links_.clear();
    if (listener_ >= 0) ::close(listener_);
    listener_ = -1;
    if (answers_ >= 0) ::close(answers_);
    answers_ = -1;
    meeting_.reset();
    code_.clear();
    active_ = false;
    asked_ = false;
    members_.clear();
    bundles_.clear();
    history_.clear();
    own_.clear();
    prints_.clear();
    lastSent_.clear();
    nextInput_ = 0;
    change_ = 0;
    compared_ = 0;
    sent_ = 0;
    waited_ = 0;
    tick_ = 0;
    guesses_.clear();
    spare_.clear();
    mine_.clear();
    sounds_ = {};
    messages_ = {};
    shown_ = corrected_ = repeated_ = 0;
    furthest_ = kFurthest;
    level_ = 0;
    cost_ = 0;
    for (auto& l : late_) l.clear();
}

void Session::end(World& world, const std::string& why) {
    ORANGE_ERROR("The session is over: %s", why.c_str());
    trouble_ = why;
    close();
    world.audio.track(nullptr);
    world.session = nullptr;  // Its own saves come back in leave(), as this world may still run a few ticks.
    if (returns) world.wish = {World::Wish::Leave, {}, 0};  // Back to the first scene, which can say what happened.
    else world.quitRequested = true;
}

void Session::leave(World& world) {
    for (const std::unique_ptr<Link>& l : links_) flush(*l);
    close();
    world.audio.track(nullptr);
    if (world.session == this) world.session = nullptr;
    world.saves.giveBack();
    world.players.clear();
    world.localPlayer = 0;
}

void Session::serve(World& world, const std::string& firstScene, unsigned seed) {
    const World::Wish wish = std::exchange(world.wish, {});
    if (wish.what == World::Wish::Nothing) return;
    const Json actions = world.input.saveActions();
    world.sessionTrouble.clear();
    if (wish.what == World::Wish::Join) {
        leave(world);
        password = wish.password;
        if (!join(world, wish.address, wish.port, 5)) world.sessionTrouble = trouble_;
        return;
    }
    const std::string scene = wish.what == World::Wish::Host ? wish.address : firstScene;
    const std::string file = world.assets.resolve(scene).string();
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) {
        world.sessionTrouble = "there is no " + scene;
        return;
    }
    world.stopPlay();
    leave(world);
    const std::string lost = trouble_;
    world.quitRequested = false;
    world.scene.loadFile(file);
    if (wish.what == World::Wish::Host) {
        title = wish.title;
        password = wish.password;
        online = static_cast<Online>(wish.online);
    }
    if (wish.what == World::Wish::Host && host(world, wish.port, seed)) return;
    world.sessionTrouble = wish.what == World::Wish::Host ? trouble_ : lost;
    world.input.setActions(actions);
    world.startPlay(seed);
}

void Session::send(Link& link, char type, const Bytes& payload) {
    if (link.secret != nullptr && link.secret->ready()) {
        Bytes plain;
        plain.reserve(payload.size() + 1);
        plain.push_back(static_cast<std::uint8_t>(type));
        plain.insert(plain.end(), payload.begin(), payload.end());
        const std::uint32_t size = static_cast<std::uint32_t>(plain.size() + Secret::kSeal);
        put(link.out, size);
        link.secret->seal(link.out, reinterpret_cast<const std::uint8_t*>(&size), sizeof size, plain.data(), plain.size());
        return;
    }
    put(link.out, static_cast<std::uint32_t>(payload.size()));
    link.out.push_back(static_cast<std::uint8_t>(type));
    link.out.insert(link.out.end(), payload.begin(), payload.end());
}

void Session::flush(Link& link) {
    if (lag > 0 && !hosting()) {
        // What was sent waits here instead, and goes out in order.
        std::deque<std::pair<double, Bytes>>& late = late_[1];
        if (!link.out.empty()) late.emplace_back(now() + lag / 2, std::exchange(link.out, {}));
        for (; !late.empty() && late.front().first <= now(); late.pop_front()) link.out.insert(link.out.end(), late.front().second.begin(), late.front().second.end());
    }
    std::size_t done = 0;
    while (done < link.out.size()) {
        const ssize_t n = ::send(link.socket, link.out.data() + done, link.out.size() - done, MSG_NOSIGNAL);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) link.gone = "the connection broke";
            break;
        }
        done += static_cast<std::size_t>(n);
    }
    sent_ += done;
    link.out.erase(link.out.begin(), link.out.begin() + static_cast<std::ptrdiff_t>(done));
}

bool Session::receive(Link& link) {
    std::uint8_t part[16384];
    const bool slow = lag > 0 && !hosting();
    std::deque<std::pair<double, Bytes>>& late = late_[0];
    for (; slow && !late.empty() && late.front().first <= now(); late.pop_front()) link.in.insert(link.in.end(), late.front().second.begin(), late.front().second.end());
    for (std::size_t total = 0; total < (hosting() ? kFromGuest : kFromHost);) {
        const ssize_t n = recv(link.socket, part, sizeof part, 0);
        if (n > 0) {
            if (slow) late.emplace_back(now() + lag / 2 + jitter * std::rand() / RAND_MAX, Bytes(part, part + n));
            else link.in.insert(link.in.end(), part, part + n);
            link.heard = now();
            total += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        return n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
    }
    return true;
}

// Whether the relay has brought both sides together. Its answer comes before everything else.
bool Session::connected(Link& link) {
    if (!link.called) return true;
    const auto end = std::find(link.in.begin(), link.in.end(), '\n');
    if (end == link.in.end()) return false;
    const std::string line(link.in.begin(), end);
    link.in.erase(link.in.begin(), end + 1);
    link.called = false;
    if (line != "OK") link.gone = line.starts_with("NO ") && line.size() < 100 ? line.substr(3) : "the relay does not answer as it should";
    return link.gone.empty();
}

bool Session::nextMessage(Link& link, char& type, Bytes& payload) {
    if (!connected(link)) return false;
    std::uint32_t size = 0;
    std::size_t at = 0;
    if (!link.gone.empty() || !get(link.in, at, size)) return false;
    if (size > (hosting() ? kFromGuest : kFromHost)) {
        link.gone = "it sends something else than a game";
        return false;
    }
    if (link.secret != nullptr && link.secret->ready()) {
        if (link.in.size() < 4 + std::size_t{size}) return false;
        if (size <= Secret::kSeal || !link.secret->open(payload, link.in.data(), 4, link.in.data() + 4, size)) {
            link.gone = link.trusted ? "somebody changed what was sent" : (code_.empty() ? "the password is not right" : "the code or the password is not right");
            if (!link.trusted) patience_ = now() + kRefusal;
            return false;
        }
        link.trusted = true;
        link.in.erase(link.in.begin(), link.in.begin() + 4 + static_cast<std::ptrdiff_t>(size));
        type = static_cast<char>(payload.front());
        payload.erase(payload.begin());
        return true;
    }
    if (link.in.size() < 5 + std::size_t{size}) return false;
    type = static_cast<char>(link.in[4]);
    payload.assign(link.in.begin() + 5, link.in.begin() + 5 + static_cast<std::ptrdiff_t>(size));
    link.in.erase(link.in.begin(), link.in.begin() + 5 + static_cast<std::ptrdiff_t>(size));
    return true;
}

// Answers the first word of a guest.
void Session::greet(Link& link) {
    if (link.asks.empty() || now() < patience_) return;
    const Bytes asks = std::exchange(link.asks, {});
    auto secret = std::make_unique<Secret>(true, link.relayed && meeting_ != nullptr ? meeting_->parts().password(password) : password);
    const Bytes own(secret->hello().begin(), secret->hello().end());
    if (!secret->meet(asks.data())) {
        link.gone = "it sends something else than a game";
        return;
    }
    send(link, 'S', own);
    link.secret = std::move(secret);
}

void Session::fromPlayer(Link& link, char type, const Bytes& payload) {
    std::size_t at = 0;
    if (link.secret == nullptr) {
        if (type == 'H' || (type == 'S' && !payload.empty() && payload[0] != kProtocol)) link.gone = "it has another version of the engine";
        else if (type != 'S' || payload.size() != 1 + Secret::kHello || !link.asks.empty()) link.gone = "it sends something else than a game";
        else link.asks.assign(payload.begin() + 1, payload.end());
        return;
    }
    if (type == 'K') return;  // Only says that it is there.
    if (type == 'H' && !link.greeted) {
        const Json hello = unpack(payload);
        if (!hello.is_object() || hello.value("protocol", Json(0)) != Json(kProtocol)) link.gone = "it has another version of the engine";
        else if (textOf(hello, "content") != uuidToString(content_)) link.gone = "the files of the game are not the same";
        if (!link.gone.empty()) return;
        link.actions = hello.value("actions", Json::object());
        link.greeted = true;
        send(link, 'W', pack(Json{{"start", start_}, {"delay", delay_}}));
        for (const Bytes& b : history_) send(link, 'B', b);
    } else if (type == 'R' && link.greeted && link.number == 0) {
        link.wants = true;
    } else if (type == 'I' && link.number > 0) {
        std::uint32_t tick = 0;
        if (!get(payload, at, tick) || tick != link.next || tick > tick_ + 1000 || !applyRuns(payload, at, link.last)) {
            link.gone = "its input makes no sense";
            return;
        }
        link.inputs[link.next++] = link.last;
    } else if (type == 'C' && link.greeted) {
        std::uint32_t tick = 0;
        std::uint64_t print = 0;
        if (!get(payload, at, tick) || !get(payload, at, print)) return;
        // A fast guest runs a tick before the host does.
        if (tick > tick_ && link.prints.size() < 8) link.prints[tick] = print;
        else compare(link, tick, print);
    } else {
        link.gone = "it sends something else than a game";
    }
}

void Session::fromHost(World& world, char type, const Bytes& payload) {
    if (type == 'K') return;
    if (type == 'X') {
        trouble_ = std::string(payload.begin(), payload.end());
    } else if (type == 'S' && payload.size() == Secret::kHello && links_.front()->secret->meet(payload.data())) {
        send(*links_.front(), 'H', pack(Json{{"protocol", kProtocol}, {"content", uuidToString(content_)}, {"actions", world.input.saveActions()}}));
    } else if (type == 'W' && !active_) {
        const Json welcome = unpack(payload);
        const auto start = welcome.is_object() ? welcome.find("start") : welcome.end();
        if (!welcome.is_object() || start == welcome.end() || !start->is_object() || !start->contains("scene") || !(*start)["scene"].is_object()) {
            trouble_ = "the host sends something else than a game";
            return;
        }
        start_ = *start;
        delay_ = welcome.contains("delay") && welcome["delay"].is_number_integer() ? std::clamp(welcome["delay"].get<int>(), 1, 30) : 2;
        world.stopPlay();
        if (!world.scene.load(start_["scene"])) {
            trouble_ = "the scene of the host is damaged";
            return;
        }
        members_[1] = Member{0, Bytes(stateSize(), 0)};
        world.localPlayer = 0;  // Until the host says who this is.
        active_ = true;
        begin(world, start_);
    } else if (type == 'B' && active_) {
        bundles_.push_back(payload);
    } else if (type == 'D' && payload.size() == 2) {
        // Two or three ticks to spare are enough for a connection that trembles a little.
        const int margin = payload[0];
        const int late = payload[1];
        change_ = late > 0 ? late : (margin == 1 ? 1 : (margin > 3 ? -(margin - 2) / 2 : 0));
        if (nextInput_ > tick_ + 60) change_ = std::min(change_, 0);  // A second is more than anybody can play with.
    } else if (type == 'Y' && payload.size() == 1) {
        world.localPlayer = payload[0];
    } else {
        trouble_ = "the host sends something else than a game";
    }
}

void Session::pump(World& world) {
    if (!active_) return;
    if (hosting()) {
        if (answers_ >= 0) Finder::answer(answers_, content_, FoundGame{title, {}, port_, static_cast<int>(members_.size()), id_, 0, !password.empty()});
        for (int s = accept(listener_, nullptr, nullptr); s >= 0; s = accept(listener_, nullptr, nullptr)) {
            prepare(s);
            auto link = std::make_unique<Link>();
            link->socket = s;
            link->heard = link->born = now();
            links_.push_back(std::move(link));
            if (links_.size() >= kMaxPlayers) links_.back()->gone = "the game is full";
        }
        if (meeting_ != nullptr) {
            for (const auto& [s, word] : meeting_->pump(static_cast<int>(members_.size()))) {
                auto link = std::make_unique<Link>();
                link->socket = s;
                link->out.assign(word.begin(), word.end());
                link->called = link->relayed = true;
                link->heard = link->born = now();
                links_.push_back(std::move(link));
                if (links_.size() >= kMaxPlayers) links_.back()->gone = "the game is full";
            }
        }
    }
    // While somebody is waited for, the others would seem to be gone as well.
    const bool sign = now() - kept_ > 1;
    if (sign) kept_ = now();
    for (const std::unique_ptr<Link>& l : links_) {
        if (sign && (l->greeted || !hosting())) send(*l, 'K', {});
        const bool open = receive(*l);
        char type = 0;
        Bytes payload;
        while (nextMessage(*l, type, payload)) {
            if (hosting()) fromPlayer(*l, type, payload);
            else fromHost(world, type, payload);
        }
        if (hosting()) greet(*l);
        if (hosting() && !l->greeted && now() - l->born > kPatience) l->gone = "it did not say what it wants";
        if (!open && l->gone.empty()) l->gone = "the connection was closed";
        if (now() - l->heard > kPatience && l->heard > 0) l->gone = "nothing was heard for too long";
        if (l->gone.empty()) flush(*l);
    }
    if (!hosting()) {
        if (!trouble_.empty()) end(world, trouble_);
        else if (!links_.front()->gone.empty() && bundles_.empty()) end(world, links_.front()->gone);
        return;
    }
    for (auto it = links_.begin(); it != links_.end();) {
        Link& l = **it;
        if (l.gone.empty() || l.number > 0) {  // Who plays leaves in seal(), at a tick that all agree on.
            ++it;
            continue;
        }
        ORANGE_WARN("Somebody could not join: %s", l.gone.c_str());
        const std::string why = std::exchange(l.gone, std::string());
        send(l, 'X', Bytes(why.begin(), why.end()));
        flush(l);
        ::close(l.socket);
        it = links_.erase(it);
    }
}

Session::Bytes Session::sample(World& world) const {
    Bytes state = world.input.state();
    put(state, world.aspect);
    std::array<std::uint8_t, kSeen> seen{};
    // What is on the screen right now is what the keys are pressed for.
    const World::Player* me = world.aims ? world.playerWith(world.localPlayer) : nullptr;
    for (const World::Player& p : world.players) {
        if (me == nullptr || p.number == me->number || p.number > static_cast<int>(kOthers) || !world.scene.valid(p.entity) || !world.scene.valid(me->entity)) continue;
        const Vec3 off = (world.shownAt(p.entity) - world.shownAt(me->entity)) * kFine;
        if (!(std::fabs(off.x) < 32000 && std::fabs(off.y) < 32000 && std::fabs(off.z) < 32000)) continue;
        std::uint8_t* to = seen.data() + static_cast<std::size_t>(p.number - 1) * 7;
        const std::int16_t fine[3] = {static_cast<std::int16_t>(std::lround(off.x)), static_cast<std::int16_t>(std::lround(off.y)), static_cast<std::int16_t>(std::lround(off.z))};
        to[0] = 1;
        std::memcpy(to + 1, fine, sizeof fine);
    }
    state.insert(state.end(), seen.begin(), seen.end());
    world.input.endTick();
    return state;
}

bool Session::ready(World& world) {
    if (!active_) return true;
    // It can go on for a moment when nothing comes.
    if (guesses()) return !bundles_.empty() || static_cast<float>(nextInput_ - tick_) < level_ + 8;
    if (!hosting()) return !bundles_.empty();
    if (!bundles_.empty()) return true;
    for (const std::unique_ptr<Link>& l : links_) {
        if (l->number > 0 && l->gone.empty() && tick_ >= members_[l->number].since && l->inputs.count(tick_) == 0) {
            if (l->since == 0) l->since = now();
            return false;
        }
    }
    seal(world);
    return true;
}

// Tells a guest how early its input comes. What it changes shows after a while, so it is not told again before that.
void Session::report(Link& l) {
    const double time = now();
    l.margin = std::min(l.margin, static_cast<int>(l.next - tick_));
    const double late = l.since > 0 ? time - std::exchange(l.since, 0.0) : 0.0;
    waited_ += late;
    if (time - l.told < 1) {
        if (late == 0 && time - l.told < 0.5) l.margin = 100;
        return;
    }
    if (late == 0 && tick_ % kReportEvery != 0) return;
    const int ticks = late > 0 ? static_cast<int>(late * 60) + 2 : 0;
    if (ticks == 0 && l.margin == 100) return;
    send(l, 'D', Bytes{static_cast<std::uint8_t>(std::min(l.margin, 100)), static_cast<std::uint8_t>(std::min(ticks, 60))});
    l.margin = 100;
    l.told = time;
}

void Session::compare(Link& link, std::uint32_t tick, std::uint64_t print) {
    const auto own = prints_.find(tick);
    if (own == prints_.end()) return;
    if (own->second != print) link.gone = "its world went another way before tick " + std::to_string(tick);
    else ++compared_;
}

// Puts the input for the next tick together.
void Session::seal(World&) {
    Bytes b;
    put(b, tick_);
    const std::size_t events = b.size();
    b.push_back(0);
    for (auto it = links_.begin(); it != links_.end();) {
        Link& l = **it;
        if (l.number > 0 && !l.gone.empty()) {
            ORANGE_INFO("Player %d is gone: %s", l.number, l.gone.c_str());
            b.push_back(kLeaves);
            b.push_back(static_cast<std::uint8_t>(l.number));
            ++b[events];
            members_.erase(l.number);
            send(l, 'X', Bytes(l.gone.begin(), l.gone.end()));
            flush(l);
            ::close(l.socket);
            it = links_.erase(it);
            continue;
        }
        if (l.wants && l.number == 0 && l.gone.empty()) {
            int number = 2;
            while (members_.count(number) != 0) ++number;
            l.number = number;
            l.last.assign(stateSize(), 0);
            l.next = tick_ + static_cast<std::uint32_t>(delay_);
            members_[number] = Member{l.next, Bytes(stateSize(), 0)};
            const Bytes actions = pack(l.actions);
            b.push_back(kJoins);
            b.push_back(static_cast<std::uint8_t>(number));
            put(b, static_cast<std::uint32_t>(actions.size()));
            b.insert(b.end(), actions.begin(), actions.end());
            ++b[events];
            send(l, 'Y', Bytes{static_cast<std::uint8_t>(number)});
            ORANGE_INFO("Player %d joins", number);
        }
        ++it;
    }
    const auto add = [&](int number, const Bytes& state) {
        b.push_back(static_cast<std::uint8_t>(number));
        putRuns(b, members_[number].state, state);
        members_[number].state = state;
    };
    const std::size_t count = b.size();
    b.push_back(0);
    if (const auto own = own_.find(tick_); own != own_.end()) {
        add(1, own->second);
        ++b[count];
        own_.erase(own);
    }
    for (const std::unique_ptr<Link>& l : links_) {
        const auto input = l->number > 0 ? l->inputs.find(tick_) : l->inputs.end();
        if (input == l->inputs.end()) continue;
        add(l->number, input->second);
        ++b[count];
        report(*l);
        l->inputs.erase(input);
    }
    history_.push_back(b);
    for (const std::unique_ptr<Link>& l : links_) {
        if (!l->greeted) continue;
        send(*l, 'B', b);
        flush(*l);
    }
    bundles_.push_back(std::move(b));
}

bool Session::open(const Bytes& b, Opened& out) {
    std::size_t at = 0;
    std::uint32_t tick = 0;
    std::uint8_t count = 0;
    if (!get(b, at, tick) || tick != tick_ || !get(b, at, count)) return false;
    for (int i = 0; i < count; ++i) {
        std::uint8_t what = 0;
        std::uint8_t number = 0;
        if (!get(b, at, what) || !get(b, at, number) || number < 2 || number > kMaxPlayers) return false;
        Json actions;
        if (what == kLeaves) {
            if (!hosting()) members_.erase(number);
        } else {
            std::uint32_t size = 0;
            if (!get(b, at, size) || size > b.size() - at) return false;
            actions = unpack(Bytes(b.begin() + static_cast<std::ptrdiff_t>(at), b.begin() + static_cast<std::ptrdiff_t>(at + size)));
            at += size;
            if (!hosting()) members_[number] = Member{tick_ + static_cast<std::uint32_t>(delay_), Bytes(stateSize(), 0)};
        }
        out.events.push_back({what, number, std::move(actions)});
    }
    if (!get(b, at, count)) return false;
    for (int i = 0; i < count; ++i) {
        std::uint8_t number = 0;
        if (!get(b, at, number)) return false;
        const auto member = members_.find(number);
        if (member == members_.end()) return false;
        // The host has the new state already.
        Bytes skipped = member->second.state;
        if (!applyRuns(b, at, hosting() ? skipped : member->second.state)) return false;
        out.inputs.emplace_back(number, member->second.state);
    }
    std::sort(out.inputs.begin(), out.inputs.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
    return true;
}

bool Session::enter(World& world, const Opened& o) {
    for (const Opened::Event& e : o.events) {
        if (e.what == kLeaves) world.removePlayer(e.number);
        else world.addPlayer(e.number, e.actions);
    }
    for (const auto& [number, state] : o.inputs) {
        if (world.playerWith(number) == nullptr) return false;
    }
    press(world, o.inputs);
    return true;
}

void Session::press(World& world, const std::vector<std::pair<int, Bytes>>& inputs) {
    world.aimed = 0;
    for (const auto& [number, state] : inputs) {
        World::Player* p = world.playerWith(number);
        if (p == nullptr) continue;
        p->input.setState(state);
        std::memcpy(&p->aspect, state.data() + state.size() - kSeen - sizeof(float), sizeof(float));
        p->seen.fill({});
        for (const World::Player& other : world.players) {
            const std::uint8_t* from = state.data() + state.size() - kSeen + static_cast<std::size_t>(other.number - 1) * 7;
            if (other.number == number || other.number > static_cast<int>(kOthers) || from[0] != 1 || !world.scene.valid(other.entity) || !world.scene.valid(p->entity)) continue;
            std::int16_t fine[3];
            std::memcpy(fine, from + 1, sizeof fine);
            const Vec3 saw = translationOf(world.scene.transform(p->entity).world) + Vec3{static_cast<float>(fine[0]), static_cast<float>(fine[1]), static_cast<float>(fine[2])} * (1 / kFine);
            p->seen[static_cast<std::size_t>(other.number)] = saw - translationOf(world.scene.transform(other.entity).world);
        }
        if (!(p->aspect > 0.05f && p->aspect < 20)) p->aspect = 16.0f / 9.0f;
    }
}

void Session::before(World& world) {
    if (!active_ || (bundles_.empty() && !ready(world))) return;
    const Bytes bundle = std::move(bundles_.front());
    bundles_.pop_front();
    // What is pressed now counts a few ticks later, when it has reached everyone.
    if (hosting()) own_[tick_ + static_cast<std::uint32_t>(delay_)] = sample(world);
    Opened o;
    if (!open(bundle, o) || !enter(world, o)) {
        end(world, "the host sends something else than a game");
        return;
    }
    if (!hosting()) sendInput(world);
}

void Session::sendInput(World& world) {
    const auto me = members_.find(world.localPlayer);
    if (me == members_.end()) {
        world.input.endTick();
        return;
    }
    if (lastSent_.empty()) {
        lastSent_.assign(stateSize(), 0);
        nextInput_ = me->second.since;
        level_ = static_cast<float>(delay_);
    }
    // One for each tick that runs. One more, and from now on it is a tick further ahead. None, and what was
    // pressed goes with the next.
    const int count = change_ < 0 ? 0 : 1 + change_;
    level_ += static_cast<float>(count - 1);
    change_ = change_ < 0 ? change_ + 1 : 0;
    for (int i = 0; i < count; ++i) {
        const Bytes state = sample(world);  // The second time without what was only just pressed.
        Bytes message;
        put(message, nextInput_);
        putRuns(message, lastSent_, state);
        lastSent_ = state;
        if (predict) mine_[nextInput_] = state;
        ++nextInput_;
        send(*links_.front(), 'I', message);
    }
}

void Session::sendPrint(std::uint64_t print) {
    Bytes message;
    put(message, tick_);
    put(message, print);
    send(*links_.front(), 'C', message);
}

std::vector<std::pair<int, Session::Bytes>> Session::guess(std::uint32_t tick) const {
    std::vector<std::pair<int, Bytes>> out;
    for (const auto& [number, member] : members_) {
        if (member.since > tick) continue;
        const auto own = mine_.find(tick);
        if (own != mine_.end() && !links_.empty() && number == me_) out.emplace_back(number, own->second);
        else out.emplace_back(number, goesOn(member.state));
    }
    return out;
}

// Where somebody saw the others only matters in a tick in which that was asked for.
bool Session::sameInputs(const std::vector<std::pair<int, Bytes>>& a, const std::vector<std::pair<int, Bytes>>& b, std::uint32_t aimed) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [&](const auto& x, const auto& y) {
        const std::size_t rest = (aimed >> x.first & 1) != 0 ? 0 : kSeen;
        return x.first == y.first && x.second.size() == y.second.size() && std::equal(x.second.begin(), x.second.end() - static_cast<std::ptrdiff_t>(rest), y.second.begin());
    });
}

void Session::dropGuess() {
    spare_.push_back(std::move(guesses_.front().before));
    guesses_.pop_front();
}

void Session::step(World& world) {
    const double started = now();
    me_ = world.localPlayer;
    if (guesses_.empty()) shown_ = tick_;
    world.audio.track(&sounds_);
    Log::reruns = &messages_;
    sendInput(world);

    const std::uint32_t was = shown_;
    std::vector<World::Slip> places;
    bool back = false;
    const auto run = [&](std::uint32_t tick) {
        sounds_.at(tick);
        messages_.at(tick);
        world.simulate();
        shown_ = tick + 1;
        if (tick < was) ++repeated_;
        if (back && shown_ == was) world.slipFrom(places);
    };
    std::erase_if(world.slips_, [&](World::Slip& s) {
        s.offset = s.offset * 0.85f;
        if (lengthSquared(s.offset) > 1e-6f) return false;
        std::vector<Entity> parts;
        if (world.scene.valid(s.entity)) world.scene.collectSubtree(s.entity, parts);
        for (const Entity e : parts) world.scene.setDisplay(e, world.scene.transform(e).world);
        return true;
    });

    // What is known by now.
    while (!bundles_.empty() && (now() - started < 0.012 || bundles_.size() <= 3)) {
        const Bytes bundle = std::move(bundles_.front());
        bundles_.pop_front();
        Opened o;
        bool good = open(bundle, o);
        if (good && !guesses_.empty() && guesses_.front().whole && o.events.empty() && sameInputs(guesses_.front().inputs, o.inputs, guesses_.front().aimed)) {
            dropGuess();
            ++tick_;
            if (tick_ % kCompareEvery == 0) sendPrint(guesses_.empty() ? world.fingerprint() : guesses_.front().print);
        } else {
            if (good && !guesses_.empty()) {
                places = world.places();
                const WorldState& then = *guesses_.front().before;
                world.putBack(then, true);
                world.audio.again(tick_, then.music, then.musicVolume);
                messages_.again(tick_);
                while (!guesses_.empty()) dropGuess();
                shown_ = tick_;
                back = true;
                ++corrected_;
            }
            good = good && enter(world, o);
            if (good) {
                run(tick_);
                ++tick_;
                if (tick_ % kCompareEvery == 0) sendPrint(world.fingerprint());
            }
        }
        if (!good) {
            Log::reruns = nullptr;
            end(world, "the host sends something else than a game");
            return;
        }
        mine_.erase(mine_.begin(), mine_.lower_bound(tick_));
    }

    // And what it will probably be like.
    const std::uint32_t goal = std::min(nextInput_, tick_ + furthest_);
    while (bundles_.empty() && shown_ < goal && (guesses_.empty() || guesses_.back().whole)) {
        Guess g;
        if (spare_.empty()) spare_.push_back(std::make_unique<WorldState>());
        g.before = std::move(spare_.back());
        spare_.pop_back();
        if (!world.keep(*g.before)) {
            if (guesses_.empty()) predict = false;  // Then everything happens when it is known.
            break;
        }
        if (shown_ % kCompareEvery == 0) g.print = world.fingerprint();
        g.inputs = guess(shown_);
        press(world, g.inputs);
        world.guessing_ = true;
        run(shown_);
        world.guessing_ = false;
        g.aimed = world.aimed;
        g.whole = world.nextScene_.empty();  // Everyone goes to another scene at a tick that is certain.
        guesses_.push_back(std::move(g));
    }
    world.audio.settle();
    messages_.settle();
    Log::reruns = nullptr;
    if (const World::Player* p = world.playerWith(world.localPlayer)) {
        world.input.wantMouseLock = p->input.wantMouseLock;
        world.input.wantText = p->input.wantText;
    }
    level_ = std::min(level_ + 0.02f, static_cast<float>(nextInput_ - tick_));
    // A computer that cannot do so much at once looks less far ahead.
    cost_ += (now() - started - cost_) * 0.05;
    if (cost_ > 0.009 && furthest_ > 1) {
        --furthest_;
        cost_ = 0.006;
    } else if (cost_ < 0.003 && furthest_ < kFurthest) {
        ++furthest_;
        cost_ = 0.0045;
    }
    flush(*links_.front());
}

void Session::after(World& world) {
    if (!active_) return;
    ++tick_;
    if (const World::Player* p = world.playerWith(world.localPlayer)) {
        world.input.wantMouseLock = p->input.wantMouseLock;
        world.input.wantText = p->input.wantText;
    }
    if (tick_ % kCompareEvery == 0) {
        const std::uint64_t print = world.fingerprint();
        if (hosting()) {
            prints_[tick_] = print;
            if (prints_.size() > 3600) prints_.erase(prints_.begin());
            for (const std::unique_ptr<Link>& l : links_) {
                if (const auto early = l->prints.extract(tick_); !early.empty()) compare(*l, tick_, early.mapped());
            }
        } else {
            sendPrint(print);
        }
    }
    if (!hosting()) {
        if (!asked_ && bundles_.size() < 8) {
            asked_ = true;
            send(*links_.front(), 'R', {});
        }
        flush(*links_.front());
    }
}

// Who is behind runs faster: a newcomer as fast as it can, and after a hiccup until only a tick or two are left.
void Session::catchUp(World& world) {
    const double started = now();
    while (active_ && !hosting() && !guesses() && bundles_.size() > 3 && world.playing() && world.session == this && now() - started < 0.012) world.tick();
}

}  // namespace orange
