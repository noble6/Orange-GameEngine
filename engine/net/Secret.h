#pragma once
// One end of a connection that nobody in between can read or change. Both sides send each other a number that is made
// for this connection only, and get the same keys from the two of them. The password is a part of that (CPace): who
// does not know it gets other keys, learns nothing about it, and can try only one password with each connection.
// Somebody who wrote everything down and learns the password later can still not read it.
//
// Without a password it keeps out those who only listen. Somebody who can change what passes could still pretend to be
// the other side.

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace orange {

class Secret {
public:
    static constexpr std::size_t kHello = 32;
    static constexpr std::size_t kSeal = 16;  // So much longer is what was sealed.

    Secret(bool host, const std::string& password);
    ~Secret();
    Secret(const Secret&) = delete;
    Secret& operator=(const Secret&) = delete;

    const std::array<std::uint8_t, kHello>& hello() const { return hello_; }  // For the other side.
    bool meet(const std::uint8_t* hello);  // That of the other side. False if it is no honest one.
    bool ready() const { return keys_ != nullptr; }

    // Adds data behind what is in out. The header travels beside it and must arrive as it is, too.
    void seal(std::vector<std::uint8_t>& out, const std::uint8_t* header, std::size_t headerSize, const std::uint8_t* data, std::size_t size);
    // What was sealed on the other side, in the same order and nothing left out. False if it is not.
    bool open(std::vector<std::uint8_t>& out, const std::uint8_t* header, std::size_t headerSize, const std::uint8_t* data, std::size_t size);

private:
    struct Keys;
    bool host_;
    std::array<std::uint8_t, 32> own_{};
    std::array<std::uint8_t, kHello> hello_{};
    std::unique_ptr<Keys> keys_;
};

}  // namespace orange
