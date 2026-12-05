#include "sha256.hpp"

#include <array>
#include <cstring>
#include <fstream>
#include <stdexcept>

namespace pal::native_v1::edge {
namespace {

constexpr std::array<std::uint32_t, 64> kRound{{
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u,
    0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu,
    0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu,
    0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
    0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u,
    0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u,
    0xc67178f2u,
}};

constexpr std::uint32_t rotr(std::uint32_t value, unsigned bits) noexcept {
    return (value >> bits) | (value << (32u - bits));
}

class Sha256 {
  public:
    void update(std::uint8_t const* data, std::size_t size) noexcept {
        for (std::size_t i = 0; i < size; ++i) {
            block_[used_++] = data[i];
            if (used_ == block_.size()) {
                compress(block_.data());
                block_bits_ += 512u;
                used_ = 0;
            }
        }
    }

    std::array<std::uint8_t, 32> finish() noexcept {
        std::size_t const tail_bits = block_bits_ + static_cast<std::uint64_t>(used_) * 8u;
        block_[used_++] = 0x80u;
        if (used_ > 56) {
            std::memset(block_.data() + used_, 0, block_.size() - used_);
            compress(block_.data());
            used_ = 0;
        }
        std::memset(block_.data() + used_, 0, 56 - used_);
        for (unsigned i = 0; i < 8; ++i) {
            block_[56 + i] = static_cast<std::uint8_t>(tail_bits >> (56u - 8u * i));
        }
        compress(block_.data());
        std::array<std::uint8_t, 32> out{};
        for (std::size_t i = 0; i < state_.size(); ++i) {
            out[i * 4 + 0] = static_cast<std::uint8_t>(state_[i] >> 24u);
            out[i * 4 + 1] = static_cast<std::uint8_t>(state_[i] >> 16u);
            out[i * 4 + 2] = static_cast<std::uint8_t>(state_[i] >> 8u);
            out[i * 4 + 3] = static_cast<std::uint8_t>(state_[i]);
        }
        return out;
    }

  private:
    void compress(std::uint8_t const* block) noexcept {
        std::array<std::uint32_t, 64> w{};
        for (std::size_t i = 0; i < 16; ++i) {
            w[i] = (static_cast<std::uint32_t>(block[i * 4 + 0]) << 24u) |
                   (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16u) |
                   (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8u) |
                   static_cast<std::uint32_t>(block[i * 4 + 3]);
        }
        for (std::size_t i = 16; i < 64; ++i) {
            std::uint32_t const s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3u);
            std::uint32_t const s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10u);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        std::array<std::uint32_t, 8> h = state_;
        for (std::size_t i = 0; i < 64; ++i) {
            std::uint32_t const s1 = rotr(h[4], 6) ^ rotr(h[4], 11) ^ rotr(h[4], 25);
            std::uint32_t const choose = (h[4] & h[5]) ^ (~h[4] & h[6]);
            std::uint32_t const temp1 = h[7] + s1 + choose + kRound[i] + w[i];
            std::uint32_t const s0 = rotr(h[0], 2) ^ rotr(h[0], 13) ^ rotr(h[0], 22);
            std::uint32_t const majority = (h[0] & h[1]) ^ (h[0] & h[2]) ^ (h[1] & h[2]);
            std::uint32_t const temp2 = s0 + majority;
            h[7] = h[6];
            h[6] = h[5];
            h[5] = h[4];
            h[4] = h[3] + temp1;
            h[3] = h[2];
            h[2] = h[1];
            h[1] = h[0];
            h[0] = temp1 + temp2;
        }
        for (std::size_t i = 0; i < state_.size(); ++i) {
            state_[i] += h[i];
        }
    }

    std::array<std::uint32_t, 8> state_{{
        0x6a09e667u,
        0xbb67ae85u,
        0x3c6ef372u,
        0xa54ff53au,
        0x510e527fu,
        0x9b05688cu,
        0x1f83d9abu,
        0x5be0cd19u,
    }};
    std::array<std::uint8_t, 64> block_{};
    std::size_t used_ = 0;
    std::uint64_t block_bits_ = 0;
};

std::string to_hex(std::array<std::uint8_t, 32> const& digest) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out(64, '0');
    for (std::size_t i = 0; i < digest.size(); ++i) {
        out[i * 2] = kDigits[digest[i] >> 4u];
        out[i * 2 + 1] = kDigits[digest[i] & 0x0fu];
    }
    return out;
}

} // namespace

std::string sha256_hex(std::span<std::uint8_t const> bytes) {
    Sha256 hash;
    hash.update(bytes.data(), bytes.size());
    return to_hex(hash.finish());
}

std::string sha256_hex(std::string_view bytes) {
    return sha256_hex(std::span<std::uint8_t const>(
        reinterpret_cast<std::uint8_t const*>(bytes.data()), bytes.size()));
}

std::string sha256_file_hex(std::filesystem::path const& file) {
    std::ifstream stream(file, std::ios::binary);
    if (!stream) {
        throw std::runtime_error("corpus package is not readable: " + file.string());
    }
    Sha256 hash;
    std::array<char, 64 * 1024> buffer{};
    while (stream) {
        stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        std::streamsize const got = stream.gcount();
        if (got > 0) {
            hash.update(reinterpret_cast<std::uint8_t const*>(buffer.data()),
                        static_cast<std::size_t>(got));
        }
    }
    if (!stream.eof()) {
        throw std::runtime_error("corpus package read failed: " + file.string());
    }
    return to_hex(hash.finish());
}

bool is_sha256_hex(std::string_view text) noexcept {
    if (text.size() != 64) {
        return false;
    }
    for (char const c : text) {
        bool const digit = c >= '0' && c <= '9';
        bool const lower = c >= 'a' && c <= 'f';
        if (!digit && !lower) {
            return false;
        }
    }
    return true;
}

} // namespace pal::native_v1::edge
