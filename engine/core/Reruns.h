#pragma once
// When a tick of the game is run a second time, because it went otherwise than expected, then its sounds and messages
// have been out already. This knows which, so that they are not heard and read twice.

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace orange {

class Reruns {
public:
    struct Item {
        std::uint32_t tick = 0;
        std::string what;
        std::uint32_t id = 0;
        bool lasting = false;
    };
    // From now on it is this tick.
    void at(std::uint32_t tick) {
        tick_ = tick;
        std::erase_if(done_, [&](const Item& i) { return i.tick + kKept < tick; });
    }
    std::uint32_t tick() const { return tick_; }
    // Everything from this tick on will run again.
    void again(std::uint32_t from) {
        for (Item& i : done_) {
            if (i.tick >= from) open_.push_back(std::move(i));
        }
        std::erase_if(done_, [&](const Item& i) { return i.tick >= from; });
    }
    // The one that was out already, if it was about now.
    std::optional<Item> find(const std::string& what) {
        for (auto it = open_.begin(); it != open_.end(); ++it) {
            if (it->what != what || it->tick > tick_ + kNear || tick_ > it->tick + kNear) continue;
            Item found = std::move(*it);
            open_.erase(it);
            return found;
        }
        return std::nullopt;
    }
    void add(const std::string& what, std::uint32_t id = 0, bool lasting = false) { done_.push_back({tick_, what, id, lasting}); }
    void rename(std::uint32_t from, std::uint32_t to) {
        for (std::vector<Item>* list : {&done_, &open_}) {
            for (Item& i : *list) if (i.id == from) i.id = to;
        }
    }
    // What did not come again after all.
    std::vector<Item> settle() { return std::exchange(open_, {}); }

private:
    static constexpr std::uint32_t kKept = 120;
    static constexpr std::uint32_t kNear = 8;
    std::uint32_t tick_ = 0;
    std::vector<Item> done_, open_;
};

}  // namespace orange
