#pragma once
#include "../include/pal_native/interop/octets/character.hpp"
#include <cstring>
#include "../include/pal_native/transfer.hpp"
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <array>
#include <algorithm>
#include <cstdint>
#include <memory>
#include <limits>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace pal::native_v1::security::fernet {
// Legacy secret-store envelope interoperability, not a new crypto protocol.
// See https://github.com/fernet/spec/blob/master/Spec.md. The crypto primitives
// and padding implementation remain OpenSSL's responsibility.
enum class Failure { malformed, authentication, limit, unavailable };
template <class T> using Outcome = std::variant<T, Failure>;
inline constexpr std::size_t max_plaintext = 16 * 1024 * 1024;
inline constexpr std::size_t prefix_size = 25, tag_size = 32, block_size = 16;
// The secret-store default remains 16 MiB. Larger authenticated archive
// envelopes have a separate explicit bound from EVP's int-sized Base64
// and cipher interfaces, not a new context-size policy.
inline constexpr std::size_t max_wire_plaintext =
    ((static_cast<std::size_t>(std::numeric_limits<int>::max()) - 1) / 4) * 3 - prefix_size -
    block_size - tag_size;
using Bytes = std::vector<unsigned char>;

template <class Buffer> struct Cleansed {
    Buffer value;
    explicit Cleansed(Buffer input) noexcept : value(transfer::move(input)) {}
    Cleansed(Cleansed const&) = delete;
    Cleansed& operator=(Cleansed const&) = delete;
    ~Cleansed() {
        if (!value.empty())
            OPENSSL_cleanse(value.data(), value.size());
    }
};

inline Outcome<Bytes> decode(std::string input, std::size_t bound, std::size_t limit) {
    Cleansed encoded(transfer::move(input));
    if (limit > max_wire_plaintext || bound > limit + prefix_size + block_size + tag_size)
        return Failure::limit;
    if (encoded.value.empty() || encoded.value.size() % 4)
        return Failure::malformed;
    if (encoded.value.size() > ((bound + 2) / 3) * 4)
        return Failure::limit;
    std::size_t padding = 0;
    for (auto it = encoded.value.begin(); it != encoded.value.end(); ++it) {
        auto c = *it;
        if (c == '=') {
            if (++padding > 2)
                return Failure::malformed;
            continue;
        }
        if (padding)
            return Failure::malformed;
        if (c == '-')
            *it = '+';
        else if (c == '_')
            *it = '/';
        else if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')))
            return Failure::malformed;
    }
    Cleansed value(Bytes(encoded.value.size() / 4 * 3));
    auto length = EVP_DecodeBlock(value.value.data(), interop::octets(encoded.value.data()),
                                  static_cast<int>(encoded.value.size()));
    if (length < 0 || std::size_t(length) < padding)
        return Failure::malformed;
    auto decoded_size = std::size_t(length) - padding;
    if (decoded_size > bound)
        return Failure::limit;
    if (padding)
        OPENSSL_cleanse(value.value.data() + decoded_size, padding);
    value.value.resize(decoded_size);
    return std::exchange(value.value, {});
}
inline Outcome<Bytes> decode(std::string input, std::size_t bound) {
    return decode(transfer::move(input), bound, max_plaintext);
}
inline Outcome<std::string> encode(Bytes value, std::size_t limit) {
    if (limit > max_wire_plaintext || value.size() > limit + prefix_size + block_size + tag_size)
        return Failure::limit;
    std::string text(4 * ((value.size() + 2) / 3) + 1, '\0');
    auto length =
        EVP_EncodeBlock(interop::octets(text.data()), value.data(), static_cast<int>(value.size()));
    if (length < 0 || std::size_t(length) != text.size() - 1)
        return Failure::unavailable;
    text.resize(std::size_t(length));
    for (auto it = text.begin(); it != text.end(); ++it) {
        auto c = *it;
        if (c == '+')
            *it = '-';
        else if (c == '/')
            *it = '_';
    }
    return text;
}
inline Outcome<std::string> encode(Bytes value) {
    return encode(transfer::move(value), max_plaintext);
}

class Key {
    std::array<unsigned char, 32> value_{};
    explicit Key(Bytes value) noexcept {
        std::copy_n(value.begin(), value_.size(), value_.begin());
        OPENSSL_cleanse(value.data(), value.size());
    }
    using Context = std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)>;

  public:
    Key(Key const&) = delete;
    Key& operator=(Key const&) = delete;
    Key(Key&& other) noexcept {
        std::memcpy(value_.data(), other.value_.data(), value_.size());
        OPENSSL_cleanse(other.value_.data(), other.value_.size());
    }
    ~Key() {
        OPENSSL_cleanse(value_.data(), value_.size());
    }
    static Outcome<Key> from_bytes(Bytes raw) {
        Cleansed value(transfer::move(raw));
        if (value.value.size() != 32)
            return Failure::malformed;
        return Key(std::exchange(value.value, {}));
    }
    static Outcome<Key> from_encoded(std::string text) {
        // The encoded key is also sensitive.
        auto raw = decode(transfer::move(text), 32);
        if (auto* error = std::get_if<Failure>(&raw))
            return *error;
        auto value = std::get<Bytes>(transfer::move(raw));
        if (value.size() != 32) {
            OPENSSL_cleanse(value.data(), value.size());
            return Failure::malformed;
        }
        return Key(transfer::move(value));
    }
    Outcome<std::string> seal(std::string plaintext, std::uint64_t timestamp,
                              std::size_t limit) const {
        Cleansed input(transfer::move(plaintext));
        if (limit > max_wire_plaintext || input.value.size() > limit)
            return Failure::limit;
        Bytes token(prefix_size + input.value.size() + block_size + tag_size);
        token[0] = 0x80;
        for (unsigned i = 0; i < 8; ++i)
            token[1 + i] = static_cast<unsigned char>(timestamp >> ((7 - i) * 8));
        if (RAND_bytes(token.data() + 9, block_size) != 1)
            return Failure::unavailable;
        Context ctx(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
        int written = 0, final = 0;
        if (!ctx ||
            EVP_EncryptInit_ex(ctx.get(), EVP_aes_128_cbc(), nullptr, value_.data() + 16,
                               token.data() + 9) != 1 ||
            EVP_EncryptUpdate(ctx.get(), token.data() + prefix_size, &written,
                              interop::octets(input.value.data()),
                              static_cast<int>(input.value.size())) != 1 ||
            EVP_EncryptFinal_ex(ctx.get(), token.data() + prefix_size + written, &final) != 1)
            return Failure::unavailable;
        auto authenticated = prefix_size + std::size_t(written) + std::size_t(final);
        unsigned int size = 0;
        if (!HMAC(EVP_sha256(), value_.data(), 16, token.data(), authenticated,
                  token.data() + authenticated, &size) ||
            size != tag_size)
            return Failure::unavailable;
        token.resize(authenticated + tag_size);
        return encode(transfer::move(token), limit);
    }
    Outcome<std::string> seal(std::string plaintext, std::uint64_t timestamp) const {
        return seal(transfer::move(plaintext), timestamp, max_plaintext);
    }
    Outcome<std::string> open(std::string token, std::size_t limit) const {
        if (limit > max_wire_plaintext)
            return Failure::limit;
        auto decoded =
            decode(transfer::move(token), limit + prefix_size + block_size + tag_size, limit);
        if (auto* error = std::get_if<Failure>(&decoded))
            return *error;
        auto raw = std::get<Bytes>(transfer::move(decoded));
        if (raw.size() < prefix_size + block_size + tag_size || raw[0] != 0x80 ||
            (raw.size() - prefix_size - tag_size) % block_size)
            return Failure::malformed;
        auto authenticated = raw.size() - tag_size;
        std::array<unsigned char, tag_size> expected{};
        unsigned int size = 0;
        if (!HMAC(EVP_sha256(), value_.data(), 16, raw.data(), authenticated, expected.data(),
                  &size) ||
            size != tag_size)
            return Failure::unavailable;
        if (CRYPTO_memcmp(expected.data(), raw.data() + authenticated, tag_size) != 0)
            return Failure::authentication;
        Context ctx(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
        if (!ctx || EVP_DecryptInit_ex(ctx.get(), EVP_aes_128_cbc(), nullptr, value_.data() + 16,
                                       raw.data() + 9) != 1)
            return Failure::unavailable;
        auto ciphertext = authenticated - prefix_size;
        Cleansed plaintext(std::string(ciphertext + block_size, '\0'));
        int written = 0, final = 0;
        if (EVP_DecryptUpdate(ctx.get(), interop::octets(plaintext.value.data()), &written,
                              raw.data() + prefix_size, static_cast<int>(ciphertext)) != 1 ||
            EVP_DecryptFinal_ex(ctx.get(), interop::octets(plaintext.value.data()) + written,
                                &final) != 1)
            return Failure::authentication;
        auto length = std::size_t(written) + std::size_t(final);
        if (length > limit)
            return Failure::limit;
        return std::string(plaintext.value.data(), length);
    }
    Outcome<std::string> open(std::string token) const {
        return open(transfer::move(token), max_plaintext);
    }
};
}
