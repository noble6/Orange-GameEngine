// Each tick is a byte that says what follows, the changed runs of the input, and once a second the fingerprint of the
// world, to notice when a replay goes another way.
//   1: runs of [skip varint][count varint][bytes], ended by a count of 0
//   2: fingerprint, 8 bytes
#include "engine/runtime/Tape.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>

#include "engine/core/Log.h"
#include "engine/runtime/World.h"
#include "engine/runtime/WorldState.h"

namespace orange {
namespace {

constexpr char kMagic[] = "OTAPE2\n";
constexpr std::uint32_t kEvery = 60;

void putNumber(std::vector<std::uint8_t>& out, std::size_t v) {
    for (; v >= 128; v >>= 7) out.push_back(static_cast<std::uint8_t>(v | 128));
    out.push_back(static_cast<std::uint8_t>(v));
}

bool getNumber(const std::vector<std::uint8_t>& in, std::size_t& at, std::size_t& v) {
    v = 0;
    for (int shift = 0; shift < 63; shift += 7) {
        if (at >= in.size()) return false;
        const std::uint8_t b = in[at++];
        v |= static_cast<std::size_t>(b & 127) << shift;
        if (b < 128) return true;
    }
    return false;
}

void begin(World& world, const Json& start) {
    world.stopPlay();
    // The file may come from somebody else, so nothing is taken for granted.
    const auto part = [&](const char* name) { return start.contains(name) ? start[name] : Json(); };
    const auto loudness = [](const Json& j, float& to) {
        if (j.is_number() && std::isfinite(j.get<float>())) to = std::clamp(j.get<float>(), 0.0f, 4.0f);
    };
    const Json saves = part("saves");
    const Json volumes = part("volumes");
    const Json seed = part("seed");
    world.input.setActions(part("actions"));
    world.saves.values = saves.is_object() ? saves : Json::object();
    loudness(part("volume"), world.audio.masterVolume);
    for (std::size_t i = 0; volumes.is_array() && i < std::min(volumes.size(), world.audio.groupVolume.size()); ++i) loudness(volumes[i], world.audio.groupVolume[i]);
    world.startPlay(seed.is_number_integer() ? seed.get<unsigned>() : 1234u);
}

}  // namespace

void putRuns(std::vector<std::uint8_t>& out, const std::vector<std::uint8_t>& before, const std::vector<std::uint8_t>& now) {
    std::size_t last = 0;
    for (std::size_t i = 0; i < now.size();) {
        if (now[i] == before[i]) {
            ++i;
            continue;
        }
        std::size_t end = i + 1;
        while (end < now.size() && now[end] != before[end]) ++end;
        putNumber(out, i - last);
        putNumber(out, end - i);
        out.insert(out.end(), now.begin() + static_cast<std::ptrdiff_t>(i), now.begin() + static_cast<std::ptrdiff_t>(end));
        last = i = end;
    }
    putNumber(out, 0);
    putNumber(out, 0);
}

bool applyRuns(const std::vector<std::uint8_t>& in, std::size_t& cursor, std::vector<std::uint8_t>& state) {
    for (std::size_t at = 0;;) {
        std::size_t skip = 0;
        std::size_t count = 0;
        if (!getNumber(in, cursor, skip) || !getNumber(in, cursor, count)) return false;
        if (count == 0) return true;
        if (skip > state.size() - at || count > state.size() - at - skip || count > in.size() - cursor) return false;
        at += skip;
        std::memcpy(state.data() + at, in.data() + cursor, count);
        at += count;
        cursor += count;
    }
}

void Tape::record(World& world, unsigned seed) {
    closeFile();
    marked_.clear();
    markEvery_ = 300;
    clean_ = true;
    start_ = Json{{"scene", world.scene.save()}, {"seed", seed}, {"saves", world.saves.values}, {"actions", world.input.saveActions()}, {"volume", world.audio.masterVolume}, {"volumes", world.audio.groupVolume}};
    data_.clear();
    cursor_ = position_ = length_ = 0;
    state_.clear();
    differs_ = -1;
    world.scene.load(start_["scene"]);
    begin(world, start_);
    mode_ = Record;
    world.tape = this;
}

Tape::Tape() = default;
Tape::~Tape() { closeFile(); }

void Tape::mark(World& world) {
    const auto after = std::lower_bound(marked_.begin(), marked_.end(), position_, [](const Mark& m, std::uint32_t p) { return m.position < p; });
    if (after != marked_.end() && after->position == position_) return;
    Mark m{position_, cursor_, state_, std::make_shared<WorldState>(), 0};
    if (!world.keep(*m.world)) return;
    m.bytes = m.world->bytes();
    marked_.insert(after, std::move(m));
    const auto all = [&] {
        std::size_t sum = 0;
        for (const Mark& k : marked_) sum += k.bytes;
        return sum;
    };
    while (marked_.size() > 2 && (marked_.size() > kMarks || all() > kMarkBytes)) {
        markEvery_ *= 2;
        std::erase_if(marked_, [&](const Mark& k) { return k.position % markEvery_ != 0; });
    }
}

bool Tape::jump(World& world, std::uint32_t tick) {
    const auto after = std::upper_bound(marked_.begin(), marked_.end(), tick, [](std::uint32_t p, const Mark& m) { return p < m.position; });
    if (after == marked_.begin()) return false;
    const Mark& m = *std::prev(after);
    if (tick >= position_ && m.position <= position_) return false;
    closeFile();
    world.putBack(*m.world);
    cursor_ = m.cursor;
    position_ = m.position;
    state_ = m.state;
    clean_ = true;
    if (differs_ > position_) differs_ = -1;
    mode_ = Replay;
    world.saves.frozen = true;
    world.tape = this;
    return true;
}

void Tape::rewind(World& world) {
    if (empty()) return;
    closeFile();
    world.stopPlay();
    world.scene.load(start_["scene"]);
    begin(world, start_);
    cursor_ = position_ = 0;
    state_.clear();
    differs_ = -1;
    clean_ = true;
    mode_ = Replay;
    world.saves.frozen = true;
    world.tape = this;
}

void Tape::takeOver(World& world) {
    std::erase_if(marked_, [&](const Mark& m) { return m.position > position_; });
    data_.resize(cursor_);
    length_ = position_;
    mode_ = Record;
    world.saves.frozen = false;
    world.input.reset();
}

void Tape::eject(World& world) {
    closeFile();
    if (world.tape == this) world.tape = nullptr;
    world.saves.frozen = false;
    mode_ = Off;
}

bool Tape::readTick(std::vector<std::uint8_t>& state) {
    if (cursor_ >= data_.size()) return false;
    const std::uint8_t what = data_[cursor_++];
    if ((what & 1) != 0) {
        if (!applyRuns(data_, cursor_, state)) return false;
    }
    return true;
}

void Tape::before(World& world) {
    if (mode_ == Off) return;
    if (marks && clean_ && differs_ < 0 && position_ % markEvery_ == 0) mark(world);
    std::vector<std::uint8_t> now = world.input.state();
    float aspect = world.aspect;
    now.resize(now.size() + sizeof aspect);
    std::memcpy(now.data() + now.size() - sizeof aspect, &aspect, sizeof aspect);
    if (state_.size() != now.size()) state_.assign(now.size(), 0);
    if (mode_ == Replay) {
        if (position_ >= length_ || !readTick(state_)) {
            // The end of the tape. From here on it is live.
            takeOver(world);
            before(world);
            return;
        }
        std::memcpy(&aspect, state_.data() + state_.size() - sizeof aspect, sizeof aspect);
        if (std::isfinite(aspect) && aspect > 0.05f && aspect < 20.0f) world.aspect = aspect;
        world.input.setState(state_);
        return;
    }
    const std::size_t what = data_.size();
    data_.push_back(0);
    if (now != state_) {
        data_[what] = 1;
        putRuns(data_, state_, now);
    }
    if ((position_ + 1) % kEvery == 0) data_[what] |= 2;
    state_ = std::move(now);
}

void Tape::after(World& world) {
    if (mode_ == Off) return;
    ++position_;
    if (position_ % kEvery != 0) {
        if (mode_ == Record) {
            length_ = position_;
            cursor_ = data_.size();
        }
        return;
    }
    std::uint64_t now = world.fingerprint();
    if (mode_ == Replay) {
        std::uint64_t then = 0;
        if (cursor_ + sizeof then > data_.size()) return;
        std::memcpy(&then, data_.data() + cursor_, sizeof then);
        cursor_ += sizeof then;
        if (now != then && differs_ < 0) differs_ = position_;
        return;
    }
    const std::uint8_t* raw = reinterpret_cast<const std::uint8_t*>(&now);
    data_.insert(data_.end(), raw, raw + sizeof now);
    length_ = position_;
    cursor_ = data_.size();
    if (file_ != nullptr) {
        std::fwrite(data_.data() + written_, 1, data_.size() - written_, file_);
        std::fflush(file_);
        written_ = data_.size();
    }
}

bool Tape::stream(const std::string& path) {
    if (empty()) return false;
    file_ = std::fopen(path.c_str(), "wb");
    if (file_ == nullptr) {
        ORANGE_ERROR("Cannot write %s", path.c_str());
        return false;
    }
    std::fputs(kMagic, file_);
    const std::string head = start_.dump(-1, ' ', false, Json::error_handler_t::replace) + "\n";
    std::fwrite(head.data(), 1, head.size(), file_);
    written_ = 0;
    return true;
}

void Tape::closeFile() {
    if (file_ == nullptr) return;
    std::fwrite(data_.data() + written_, 1, data_.size() - written_, file_);
    std::fclose(file_);
    file_ = nullptr;
}

bool Tape::save(const std::string& path) const {
    std::ofstream out(path, std::ios::binary);
    out << kMagic << start_.dump(-1, ' ', false, Json::error_handler_t::replace) << '\n';
    out.write(reinterpret_cast<const char*>(data_.data()), static_cast<std::streamsize>(data_.size()));
    if (out.flush()) return true;
    ORANGE_ERROR("Cannot write %s", path.c_str());
    return false;
}

bool Tape::load(const std::string& path, std::string* error) {
    const auto fail = [&](const char* why) {
        if (error != nullptr) *error = why;
        ORANGE_ERROR("Cannot replay %s: %s", path.c_str(), why);
        return false;
    };
    std::ifstream in(path, std::ios::binary);
    std::string magic;
    std::string head;
    if (!in || !std::getline(in, magic) || magic + "\n" != kMagic || !std::getline(in, head)) return fail("not a recording");
    Json start = Json::parse(head, nullptr, false);
    if (!start.is_object() || !start.contains("scene") || !start["scene"].is_object()) return fail("the start of it is damaged");
    closeFile();
    start_ = std::move(start);
    marked_.clear();
    markEvery_ = 300;
    data_.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    mode_ = Off;
    position_ = length_ = 0;
    // Count what is there. A recording that ended with a crash may stop in the middle of a tick.
    std::vector<std::uint8_t> state(Input().state().size() + sizeof(float), 0);
    std::size_t good = 0;
    for (cursor_ = 0; cursor_ < data_.size();) {
        const bool print = (data_[cursor_] & 2) != 0;
        if (!readTick(state) || (print && cursor_ + 8 > data_.size())) break;
        if (print) cursor_ += 8;
        good = cursor_;
        ++length_;
    }
    data_.resize(good);
    cursor_ = 0;
    return true;
}

}  // namespace orange
