#pragma once
// Keeps many small pieces of JSON that look alike in little memory. Keys, and texts and objects that come up again, are
// stored once for all of them, and numbers as plain bytes. What comes out is equal to what went in.

#include <array>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <unordered_map>
#include <vector>

namespace orange {

class JsonPacker {
public:
    using Json = nlohmann::json;
    std::vector<std::uint8_t> pack(const Json& json);
    Json unpack(const std::vector<std::uint8_t>& bytes) const;  // Only of what this packer has packed.
    std::size_t shared() const { return texts_.size() + objects_.size(); }

private:
    struct Table {
        std::vector<std::string> items;
        std::unordered_map<std::string, std::uint32_t> ids;
        std::size_t size() const { return items.size(); }
        std::uint32_t add(const std::string& item);
    };
    void write(std::string& out, const Json& json);
    void text(std::string& out, const std::string& s);
    Json read(const std::uint8_t*& at) const;
    bool again(const std::string& bytes);  // Whether it came up lately.

    Table texts_;
    Table objects_;  // As packed bytes.
    std::array<std::uint64_t, 8192> lately_{};
};

}  // namespace orange
