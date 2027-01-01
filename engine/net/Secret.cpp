#include "engine/net/Secret.h"

#include <monocypher.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/random.h>
#endif

#include <cstdlib>
#include <cstring>

#include "engine/core/Log.h"

namespace orange {
namespace {

constexpr char kPoint[] = "Orange engine, password to point, 1";
constexpr char kBoth[] = "Orange engine, keys of a connection, 1";

}  // namespace

struct Secret::Keys {
    crypto_aead_ctx out, in;
};

Secret::Secret(bool host, const std::string& password) : host_(host) {
    if (getentropy(own_.data(), own_.size()) != 0) {
        ORANGE_ERROR("The system gives no random numbers, so nothing can be kept secret");  // Cannot go on with a key that others could guess.
        std::abort();
    }
    // The password chooses the point of the curve that both start from.
    std::uint8_t hash[32], point[32];
    crypto_blake2b_ctx c;
    crypto_blake2b_init(&c, sizeof hash);
    crypto_blake2b_update(&c, reinterpret_cast<const std::uint8_t*>(kPoint), sizeof kPoint);
    crypto_blake2b_update(&c, reinterpret_cast<const std::uint8_t*>(password.data()), password.size());
    crypto_blake2b_final(&c, hash);
    crypto_elligator_map(point, hash);
    crypto_x25519(hello_.data(), own_.data(), point);
    crypto_wipe(hash, sizeof hash);
    crypto_wipe(point, sizeof point);
}

Secret::~Secret() {
    crypto_wipe(own_.data(), own_.size());
    if (keys_ != nullptr) crypto_wipe(keys_.get(), sizeof(Keys));
}

bool Secret::meet(const std::uint8_t* hello) {
    static constexpr std::uint8_t kNone[32]{};
    std::uint8_t shared[32], keys[64];
    crypto_x25519(shared, own_.data(), hello);
    if (ready() || crypto_verify32(shared, kNone) == 0) return false;  // Some numbers lead to the same for everybody.
    crypto_blake2b_ctx c;
    crypto_blake2b_init(&c, sizeof keys);
    crypto_blake2b_update(&c, reinterpret_cast<const std::uint8_t*>(kBoth), sizeof kBoth);
    crypto_blake2b_update(&c, shared, sizeof shared);
    crypto_blake2b_update(&c, host_ ? hello : hello_.data(), kHello);  // That of the guest first.
    crypto_blake2b_update(&c, host_ ? hello_.data() : hello, kHello);
    crypto_blake2b_final(&c, keys);
    keys_ = std::make_unique<Keys>();
    static constexpr std::uint8_t kStart[24]{};  // These keys are used for nothing else, and counting goes on from here.
    crypto_aead_init_x(host_ ? &keys_->in : &keys_->out, keys, kStart);
    crypto_aead_init_x(host_ ? &keys_->out : &keys_->in, keys + 32, kStart);
    crypto_wipe(shared, sizeof shared);
    crypto_wipe(keys, sizeof keys);
    crypto_wipe(own_.data(), own_.size());
    return true;
}

void Secret::seal(std::vector<std::uint8_t>& out, const std::uint8_t* header, std::size_t headerSize, const std::uint8_t* data, std::size_t size) {
    const std::size_t at = out.size();
    out.resize(at + kSeal + size);
    crypto_aead_write(&keys_->out, out.data() + at + kSeal, out.data() + at, header, headerSize, data, size);
}

bool Secret::open(std::vector<std::uint8_t>& out, const std::uint8_t* header, std::size_t headerSize, const std::uint8_t* data, std::size_t size) {
    if (size < kSeal) return false;
    out.resize(size - kSeal);
    return crypto_aead_read(&keys_->in, out.data(), data, header, headerSize, data + kSeal, size - kSeal) == 0;
}

}  // namespace orange
