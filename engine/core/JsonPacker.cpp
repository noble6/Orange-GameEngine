#include "engine/core/JsonPacker.h"

#include <cstring>
#include <limits>

namespace orange {
namespace {

enum Tag : std::uint8_t { Null, False, True, Int, Uint, Float, Double, Text, KnownText, Id, Array, Floats, Object, KnownObject };

void number(std::string& out, std::uint64_t v) {
    for (; v >= 128; v >>= 7) out += static_cast<char>(v | 128);
    out += static_cast<char>(v);
}

std::uint64_t number(const std::uint8_t*& at) {
    std::uint64_t v = 0;
    for (int shift = 0;; shift += 7) {
        const std::uint8_t b = *at++;
        v |= static_cast<std::uint64_t>(b & 127) << shift;
        if (b < 128) return v;
    }
}

template <class T>
void raw(std::string& out, T v) {
    char bytes[sizeof v];
    std::memcpy(bytes, &v, sizeof v);
    out.append(bytes, sizeof v);
}

template <class T>
T raw(const std::uint8_t*& at) {
    T v;
    std::memcpy(&v, at, sizeof v);
    at += sizeof v;
    return v;
}

// Nearly all numbers of a scene were floats before.
bool isFloat(const nlohmann::json& j) {
    if (!j.is_number_float()) return false;
    const double d = j.get<double>();
    if (!(d >= -static_cast<double>(std::numeric_limits<float>::max()) && d <= static_cast<double>(std::numeric_limits<float>::max()))) return false;
    const double back = static_cast<double>(static_cast<float>(d));
    return std::memcmp(&back, &d, sizeof d) == 0;
}

// Sixteen hexadecimal digits, as the ids of entities are written.
bool isId(const std::string& s, std::uint64_t& v) {
    if (s.size() != 16) return false;
    v = 0;
    for (const char c : s) {
        const int digit = c >= '0' && c <= '9' ? c - '0' : (c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1);
        if (digit < 0) return false;
        v = v << 4 | static_cast<std::uint64_t>(digit);
    }
    return true;
}

}  // namespace

std::uint32_t JsonPacker::Table::add(const std::string& item) {
    const auto [it, fresh] = ids.try_emplace(item, static_cast<std::uint32_t>(items.size()));
    if (fresh) items.push_back(item);
    return it->second;
}

bool JsonPacker::again(const std::string& bytes) {
    std::uint64_t h = 0xCBF29CE484222325ull;
    for (const char c : bytes) h = (h ^ static_cast<std::uint8_t>(c)) * 0x100000001B3ull;
    h ^= h >> 29;
    std::uint64_t& seen = lately_[h % lately_.size()];
    return std::exchange(seen, h) == h;
}

void JsonPacker::text(std::string& out, const std::string& s) {
    std::uint64_t id = 0;
    if (isId(s, id)) {
        out += static_cast<char>(Id);
        raw(out, id);
        return;
    }
    const auto known = texts_.ids.find(s);
    if (known != texts_.ids.end() || (s.size() > 2 && s.size() < 256 && again(s))) {
        out += static_cast<char>(KnownText);
        number(out, known != texts_.ids.end() ? known->second : texts_.add(s));
        return;
    }
    out += static_cast<char>(Text);
    number(out, s.size());
    out += s;
}

void JsonPacker::write(std::string& out, const Json& j) {
    switch (j.type()) {
        case Json::value_t::boolean: out += static_cast<char>(j.get<bool>() ? True : False); return;
        case Json::value_t::number_integer: {
            const std::int64_t v = j.get<std::int64_t>();
            out += static_cast<char>(Int);
            number(out, static_cast<std::uint64_t>(v) << 1 ^ static_cast<std::uint64_t>(v >> 63));
            return;
        }
        case Json::value_t::number_unsigned:
            out += static_cast<char>(Uint);
            number(out, j.get<std::uint64_t>());
            return;
        case Json::value_t::number_float:
            if (isFloat(j)) {
                out += static_cast<char>(Float);
                raw(out, j.get<float>());
            } else {
                out += static_cast<char>(Double);
                raw(out, j.get<double>());
            }
            return;
        case Json::value_t::string: text(out, j.get_ref<const std::string&>()); return;
        case Json::value_t::array: {
            bool floats = !j.empty();
            for (const Json& v : j) floats = floats && isFloat(v);
            out += static_cast<char>(floats ? Floats : Array);
            number(out, j.size());
            for (const Json& v : j) {
                if (floats) raw(out, v.get<float>());
                else write(out, v);
            }
            return;
        }
        case Json::value_t::object: {
            std::string own;
            own += static_cast<char>(Object);
            number(own, j.size());
            for (const auto& [key, v] : j.items()) {
                number(own, texts_.add(key));
                write(own, v);
            }
            const auto known = own.size() > 4 ? objects_.ids.find(own) : objects_.ids.end();
            if (known != objects_.ids.end() || (own.size() > 4 && own.size() < 4096 && again(own))) {
                out += static_cast<char>(KnownObject);
                number(out, known != objects_.ids.end() ? known->second : objects_.add(own));
            } else {
                out += own;
            }
            return;
        }
        default: out += static_cast<char>(Null); return;
    }
}

nlohmann::json JsonPacker::read(const std::uint8_t*& at) const {
    switch (*at++) {
        case False: return false;
        case True: return true;
        case Int: {
            const std::uint64_t v = number(at);
            return static_cast<std::int64_t>(v >> 1 ^ (~(v & 1) + 1));
        }
        case Uint: return number(at);
        case Float: return static_cast<double>(raw<float>(at));
        case Double: return raw<double>(at);
        case Text: {
            const std::size_t size = number(at);
            std::string s(reinterpret_cast<const char*>(at), size);
            at += size;
            return s;
        }
        case KnownText: return texts_.items[number(at)];
        case Id: {
            static const char digits[] = "0123456789abcdef";
            const std::uint64_t v = raw<std::uint64_t>(at);
            std::string s(16, '0');
            for (std::size_t i = 0; i < 16; ++i) s[i] = digits[v >> (60 - 4 * i) & 15];
            return s;
        }
        case Array:
        case Floats: {
            const bool floats = at[-1] == Floats;
            const std::size_t count = number(at);
            Json j = Json::array();
            auto& list = j.get_ref<Json::array_t&>();
            list.reserve(count);
            for (std::size_t i = 0; i < count; ++i) list.push_back(floats ? Json(static_cast<double>(raw<float>(at))) : read(at));
            return j;
        }
        case Object: {
            const std::size_t count = number(at);
            Json j = Json::object();
            auto& map = j.get_ref<Json::object_t&>();
            for (std::size_t i = 0; i < count; ++i) {
                const std::string& key = texts_.items[number(at)];
                map.emplace_hint(map.end(), key, read(at));
            }
            return j;
        }
        case KnownObject: {
            const std::uint8_t* inside = reinterpret_cast<const std::uint8_t*>(objects_.items[number(at)].data());
            return read(inside);
        }
        default: return nullptr;
    }
}

std::vector<std::uint8_t> JsonPacker::pack(const Json& json) {
    std::string out;
    write(out, json);
    return {out.begin(), out.end()};
}

nlohmann::json JsonPacker::unpack(const std::vector<std::uint8_t>& bytes) const {
    const std::uint8_t* at = bytes.data();
    return bytes.empty() ? Json() : read(at);
}

}  // namespace orange
