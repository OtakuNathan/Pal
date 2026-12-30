#pragma once
#include "../include/pal_native/transfer.hpp"
#include "record_limits.hpp"
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <array>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace pal::native_v1::persistence {
using Bytes = std::vector<unsigned char>;
using Hash = std::array<unsigned char, 32>;
constexpr std::size_t head_size = 120, record_header_size = 104, tag_size = 16;
constexpr std::uint64_t max_extent = 8ull * 1024 * 1024 * 1024;
// OpenSSL's update APIs take signed int byte counts. Dynamic lengths are
// checked against max_record before conversion in both seal and open_record.
static_assert(max_record <= std::numeric_limits<int>::max());
static_assert(record_header_size <= std::numeric_limits<int>::max());
constexpr std::string_view head_magic = "PALJNL2H", record_magic = "PALJNL2R";
enum class Code {
    ok,
    invalid,
    authentication,
    io,
    busy,
    stale,
    legacy_present,
    overflow,
    unavailable,
    uncertain,
    cleanup
};
enum class Extent { not_applied, committed, unknown };
struct Failure {
    Code code = Code::ok;
    int system = 0;
    Extent extent = Extent::not_applied;
    int cleanup = 0;
    [[nodiscard]] bool ok() const noexcept {
        return code == Code::ok;
    }
};
template <class T> struct Outcome {
    Failure failure{};
    T value{};
};
struct Head {
    Hash generation{};
    std::uint64_t sequence = 0, extent = 0;
    Hash tail{};
    friend bool operator==(Head, Head) = default;
};
enum class RecordKind : unsigned char { base = 1, delta = 2 };
struct Record {
    RecordKind kind;
    std::uint64_t sequence, previous;
    Hash prior{};
    Bytes payload;
};
struct PackedRecord {
    Bytes bytes;
    Hash digest;
};

inline void append64(Bytes* data, std::uint64_t number) {
    for (int shift = 56; shift >= 0; shift -= 8)
        data->push_back(static_cast<unsigned char>(number >> shift));
}
inline std::uint64_t read64(std::span<unsigned char const> bytes, std::size_t offset) noexcept {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8; ++i)
        value = (value << 8) | bytes[offset + i];
    return value;
}
inline void append(Bytes* data, std::span<unsigned char const> bytes) {
    data->insert(data->end(), bytes.begin(), bytes.end());
}
inline Bytes prefix(std::string_view magic) {
    return Bytes(magic.begin(), magic.end());
}
inline Hash slice_hash(std::span<unsigned char const> input, std::size_t offset) {
    Hash value{};
    std::copy_n(input.subspan(offset).begin(), value.size(), value.begin());
    return value;
}
inline std::string hex(Hash value) {
    constexpr char alphabet[] = "0123456789abcdef";
    std::string text;
    text.reserve(64);
    for (auto x : value) {
        text.push_back(alphabet[x >> 4]);
        text.push_back(alphabet[x & 15]);
    }
    return text;
}
inline Outcome<Hash> random_hash() noexcept {
    Hash result{};
    if (RAND_bytes(result.data(), result.size()) != 1)
        return {{Code::unavailable}};
    return {{}, result};
}
inline Outcome<Hash> sha256_bytes(std::span<std::byte const> bytes) noexcept {
    Hash result{};
    unsigned int size = 0;
    if (EVP_Digest(bytes.data(), bytes.size(), result.data(), &size, EVP_sha256(), nullptr) != 1 ||
        size != result.size())
        return {{Code::unavailable}};
    return {{}, result};
}
inline Outcome<Hash> sha256(std::span<unsigned char const> bytes) noexcept {
    return sha256_bytes(std::as_bytes(bytes));
}
inline Outcome<Hash> sha256_text(std::string_view text) noexcept {
    return sha256_bytes(std::as_bytes(std::span(text)));
}
using HashView = std::span<unsigned char const, std::tuple_size_v<Hash>>;
inline Outcome<Hash> hmac256(HashView key, std::span<unsigned char const> data) noexcept {
    Hash result{};
    unsigned int size = 0;
    if (!HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()), data.data(), data.size(),
              result.data(), &size) ||
        size != result.size())
        return {{Code::unavailable}};
    return {{}, result};
}
inline bool equal_hash(HashView a, HashView b) noexcept {
    return CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
}
struct OpenRecord {
    Record record;
    Hash digest;
    std::size_t consumed;
};
class Key {
    Hash value_{};
    [[nodiscard]] Outcome<Hash> head_mac(std::span<unsigned char const> body) const;
    [[nodiscard]] Outcome<Hash> record_key(Hash generation, Hash salt) const;

  public:
    explicit Key(Hash value) noexcept : value_(value) {
        OPENSSL_cleanse(value.data(), value.size());
    }
    Key(Key const&) = delete;
    Key& operator=(Key const&) = delete;
    Key(Key&& other) noexcept {
        std::memcpy(value_.data(), other.value_.data(), value_.size());
        OPENSSL_cleanse(other.value_.data(), other.value_.size());
    }
    ~Key() {
        OPENSSL_cleanse(value_.data(), value_.size());
    }
    [[nodiscard]] Outcome<Hash> derive(std::span<unsigned char const> input) const noexcept {
        return hmac256(value_, input);
    }
    [[nodiscard]] Outcome<Bytes> encode_head(Head head) const;
    [[nodiscard]] Outcome<Head> decode_head(Bytes data) const;
    [[nodiscard]] Outcome<PackedRecord> seal(Hash generation, Record record) const;
    [[nodiscard]] Outcome<OpenRecord> open_record(Hash generation,
                                                  std::span<unsigned char const> data) const;
};
inline Outcome<Hash> Key::head_mac(std::span<unsigned char const> body) const {
    auto purpose = derive(prefix("pal-resident-v2/head"));
    if (!purpose.failure.ok())
        return {purpose.failure};
    Key key(purpose.value);
    OPENSSL_cleanse(purpose.value.data(), purpose.value.size());
    return key.derive(body);
}
inline Outcome<Bytes> Key::encode_head(Head head) const {
    if (!head.sequence || head.extent < record_header_size + tag_size || head.extent > max_extent)
        return {{Code::invalid}};
    auto data = prefix(head_magic);
    data.reserve(head_size);
    append(&data, head.generation);
    append64(&data, head.sequence);
    append64(&data, head.extent);
    append(&data, head.tail);
    auto mac = head_mac(data);
    if (!mac.failure.ok())
        return {mac.failure};
    append(&data, mac.value);
    return {{}, transfer::move(data)};
}
inline Outcome<Head> Key::decode_head(Bytes data) const {
    if (data.size() != head_size)
        return {{Code::invalid}};
    auto actual = slice_hash(data, 88);
    data.resize(88);
    auto expected = head_mac(data);
    if (!expected.failure.ok())
        return {expected.failure};
    if (!equal_hash(actual, expected.value))
        return {{Code::authentication}};
    if (!std::equal(head_magic.begin(), head_magic.end(), data.begin()))
        return {{Code::invalid}};
    Head result{slice_hash(data, 8), read64(data, 40), read64(data, 48), slice_hash(data, 56)};
    if (!result.sequence || result.extent < record_header_size + tag_size ||
        result.extent > max_extent)
        return {{Code::invalid}};
    return {{}, result};
}
struct CipherDeleter {
    void operator()(EVP_CIPHER_CTX* p) const noexcept {
        EVP_CIPHER_CTX_free(p);
    }
};
using Cipher = std::unique_ptr<EVP_CIPHER_CTX, CipherDeleter>;
inline Outcome<Hash> Key::record_key(Hash generation, Hash salt) const {
    auto label = prefix("pal-resident-v2/record");
    append(&label, generation);
    append(&label, salt);
    return derive(label);
}
// Each attempt draws a fresh 256-bit salt. The independently derived record
// key and its 96-bit nonce are never reused by sequence retries/tail recovery.
// Header and generation are authenticated, not encrypted; payload is opaque.
inline Outcome<PackedRecord> Key::seal(Hash generation, Record record) const {
    if (record.payload.empty() || record.payload.size() > max_record || !record.sequence)
        return {{Code::invalid}};
    auto salt = random_hash();
    if (!salt.failure.ok())
        return {salt.failure};
    auto derived = record_key(generation, salt.value);
    if (!derived.failure.ok())
        return {derived.failure};
    // OpenSSL ABI needs local byte access; derived key is cleansed below.
    auto out = prefix(record_magic);
    out.reserve(record_header_size + record.payload.size() + tag_size);
    out.push_back(static_cast<unsigned char>(record.kind));
    out.insert(out.end(), 7, 0);
    append64(&out, record.sequence);
    append64(&out, record.previous);
    append64(&out, record.payload.size());
    append(&out, salt.value);
    append(&out, record.prior);
    Cipher ctx(EVP_CIPHER_CTX_new());
    int count = 0, tail = 0;
    bool initialized = out.size() == record_header_size && ctx &&
                       EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr,
                                          derived.value.data(), salt.value.data()) == 1;
    OPENSSL_cleanse(derived.value.data(), derived.value.size());
    if (!initialized ||
        EVP_EncryptUpdate(ctx.get(), nullptr, &count, generation.data(), generation.size()) != 1 ||
        EVP_EncryptUpdate(ctx.get(), nullptr, &count, out.data(), record_header_size) != 1)
        return {{Code::unavailable}};
    auto plain_size = record.payload.size();
    out.resize(record_header_size + plain_size + tag_size);
    if (EVP_EncryptUpdate(ctx.get(), out.data() + record_header_size, &count, record.payload.data(),
                          static_cast<int>(plain_size)) != 1 ||
        count != static_cast<int>(plain_size) ||
        EVP_EncryptFinal_ex(ctx.get(), out.data() + record_header_size + count, &tail) != 1 ||
        tail != 0 ||
        EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, tag_size,
                            out.data() + record_header_size + plain_size) != 1)
        return {{Code::unavailable}};
    auto digest = sha256(out);
    if (!digest.failure.ok())
        return {digest.failure};
    return {{}, {transfer::move(out), digest.value}};
}
inline Outcome<OpenRecord> Key::open_record(Hash generation,
                                            std::span<unsigned char const> data) const {
    if (data.size() < record_header_size + tag_size ||
        !std::equal(record_magic.begin(), record_magic.end(), data.begin()) ||
        (data[8] != 1 && data[8] != 2) ||
        std::any_of(data.begin() + 9, data.begin() + 16, [](auto x) { return x != 0; }))
        return {{Code::invalid}};
    auto size = read64(data, 32);
    if (!size || size > max_record || size > data.size() - record_header_size - tag_size)
        return {{Code::invalid}};
    auto salt = slice_hash(data, 40), prior = slice_hash(data, 72);
    auto derived = record_key(generation, salt);
    if (!derived.failure.ok())
        return {derived.failure};
    Cipher ctx(EVP_CIPHER_CTX_new());
    bool initialized = ctx && EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr,
                                                 derived.value.data(), salt.data()) == 1;
    OPENSSL_cleanse(derived.value.data(), derived.value.size());
    int count = 0, tail = 0;
    if (!initialized ||
        EVP_DecryptUpdate(ctx.get(), nullptr, &count, generation.data(), generation.size()) != 1 ||
        EVP_DecryptUpdate(ctx.get(), nullptr, &count, data.data(), record_header_size) != 1)
        return {{Code::unavailable}};
    // EVP_CTRL_GCM_SET_TAG takes mutable storage. Keep the mapping read-only.
    std::array<unsigned char, tag_size> tag{};
    std::memcpy(tag.data(), data.data() + record_header_size + size, tag.size());
    Bytes plain(size);
    if (EVP_DecryptUpdate(ctx.get(), plain.data(), &count, data.data() + record_header_size,
                          static_cast<int>(size)) != 1 ||
        count != static_cast<int>(size) ||
        EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, tag_size, tag.data()) != 1 ||
        EVP_DecryptFinal_ex(ctx.get(), plain.data() + count, &tail) != 1 || tail != 0) {
        OPENSSL_cleanse(plain.data(), plain.size());
        return {{Code::authentication}};
    }
    auto consumed = record_header_size + size + tag_size;
    auto digest = sha256(data.first(consumed));
    if (!digest.failure.ok())
        return {digest.failure};
    return {{},
            {Record{static_cast<RecordKind>(data[8]), read64(data, 16), read64(data, 24), prior,
                    transfer::move(plain)},
             digest.value, consumed}};
}
}
