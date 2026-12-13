#include "sha256.hpp"
#include "sha256_core.hpp"

#include <array>
#include <cstring>
#include <fstream>
#include <stdexcept>

namespace pal::native_v1::edge {
namespace {

using digest_detail::Sha256;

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
