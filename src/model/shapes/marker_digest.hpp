#pragma once
#include "../../include/pal_native/transfer.hpp"
#include "shape_validation.hpp"
#include "wire_json.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <openssl/sha.h>
#include <openssl/evp.h>
#include <memory>
#include <optional>

namespace pal::native_v1::model::shapes {

// Python's canonical sorted compact JSON is the cache boundary contract.
// For finite binary64 numbers, retain shortest round-trip digits and apply
// the Python repr fixed/exponent cutoffs (not the provider wire spelling).
enum class FloatEncoding : std::uint8_t { ok, spelling, exponent };
inline Failure float_refusal(FloatEncoding reason) {
    return invalid_shape_request(reason == FloatEncoding::exponent
                                     ? "cache boundary float exponent"
                                     : "cache boundary float spelling");
}
inline FloatEncoding append_python_float(double value, std::string* out) {
    std::array<char, 64> buffer{};
    auto converted = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value,
                                   std::chars_format::general);
    if (converted.ec != std::errc{})
        return FloatEncoding::spelling;
    std::string_view raw(buffer.data(), static_cast<std::size_t>(converted.ptr - buffer.data()));
    if (raw.starts_with('-')) {
        *out += '-';
        raw.remove_prefix(1);
    }
    auto e = raw.find_first_of("eE");
    auto mantissa = raw.substr(0, e);
    int exponent = 0;
    if (e != raw.npos) {
        auto field = raw.substr(e + 1);
        if (field.starts_with('+'))
            field.remove_prefix(1);
        auto parsed = std::from_chars(field.data(), field.data() + field.size(), exponent);
        if (parsed.ec != std::errc{} || parsed.ptr != field.data() + field.size())
            return FloatEncoding::exponent;
    }
    auto dot = mantissa.find('.');
    auto before = dot == mantissa.npos ? mantissa.size() : dot;
    std::string digits;
    digits.reserve(mantissa.size());
    for (char c : mantissa)
        if (c != '.')
            digits += c;
    auto nonzero = digits.find_first_not_of('0');
    if (nonzero == digits.npos) {
        *out += "0.0";
        return {};
    }
    exponent += static_cast<int>(before) - 1 - static_cast<int>(nonzero);
    digits.erase(0, nonzero);
    while (digits.size() > 1 && digits.back() == '0')
        digits.pop_back();
    if (exponent >= -4 && exponent < 16) {
        auto position = exponent + 1;
        if (position <= 0) {
            *out += "0.";
            out->append(static_cast<std::size_t>(-position), '0');
            *out += digits;
        } else if (static_cast<std::size_t>(position) >= digits.size()) {
            *out += digits;
            out->append(static_cast<std::size_t>(position) - digits.size(), '0');
            *out += ".0";
        } else {
            out->append(digits, 0, static_cast<std::size_t>(position));
            *out += '.';
            out->append(digits, static_cast<std::size_t>(position));
        }
    } else {
        *out += digits.front();
        if (digits.size() > 1) {
            *out += '.';
            out->append(digits, 1);
        }
        *out += 'e';
        *out += exponent < 0 ? '-' : '+';
        auto magnitude = std::to_string(exponent < 0 ? -exponent : exponent);
        if (magnitude.size() < 2)
            *out += '0';
        *out += magnitude;
    }
    return {};
}
inline FloatEncoding append_sorted_json(ir::Json const* value, std::string* out) {
    if (value->is_number_float())
        return append_python_float(value->get<double>(), out);
    if (value->is_object()) {
        std::vector<std::string_view> keys;
        keys.reserve(value->size());
        for (auto it = value->begin(); it != value->end(); ++it)
            keys.push_back(it.key());
        std::sort(keys.begin(), keys.end());
        *out += '{';
        bool first = true;
        for (auto key : keys) {
            if (!first)
                *out += ',';
            first = false;
            *out += ir::Json(std::string(key)).dump();
            *out += ':';
            auto member = value->find(key);
            if (auto error = append_sorted_json(&*member, out); error != FloatEncoding::ok)
                return error;
        }
        *out += '}';
    } else if (value->is_array()) {
        *out += '[';
        bool first = true;
        for (auto item = (*value).cbegin(); item != (*value).cend(); ++item) {
            if (!first)
                *out += ',';
            first = false;
            if (auto error = append_sorted_json(&*item, out); error != FloatEncoding::ok)
                return error;
        }
        *out += ']';
    } else
        *out += value->dump();
    return {};
}
inline ShapeResult<std::string> sorted_cache_json(ir::Json const* value) {
    if (auto error = validate_wire_json(value))
        return request_ir_failure(error->kind, std::string(error->diagnostic));
    std::string bytes;
    if (auto error = append_sorted_json(value, &bytes); error != FloatEncoding::ok)
        return float_refusal(error);
    return bytes;
}
// Shared canonical envelope for Chat and Messages prefix accounting.
// Leave the content seam open: each protocol supplies its own brackets,
// text normalization and per-block boundaries.
struct CanonicalRow {
    std::string before = "{", after;
    static ShapeResult<CanonicalRow> split(ir::Json const* row) {
        std::vector<std::string_view> keys;
        keys.reserve(row->size());
        for (auto it = row->cbegin(); it != row->cend(); ++it)
            keys.push_back(it.key());
        std::ranges::sort(keys);
        CanonicalRow result;
        bool past = false, first = true;
        for (auto key : keys) {
            auto* out = past ? &result.after : &result.before;
            if (!first)
                *out += ',';
            first = false;
            *out += ir::Json(std::string(key)).dump();
            *out += ':';
            if (key == "content") {
                past = true;
                continue;
            }
            auto member = row->find(key);
            if (auto error = validate_wire_json(&*member))
                return request_ir_failure(error->kind, std::string(error->diagnostic));
            if (auto error = append_sorted_json(&*member, out); error != FloatEncoding::ok)
                return float_refusal(error);
        }
        result.after += '}';
        return result;
    }
};
struct CanonicalValue {
    ir::Json value;
    ShapeResult<std::string> encode() const {
        return sorted_cache_json(&value);
    }
};
struct CacheDigest {
  private:
    struct FreeContext {
        void operator()(EVP_MD_CTX* ctx) const noexcept {
            EVP_MD_CTX_free(ctx);
        }
    };
    using Context = std::unique_ptr<EVP_MD_CTX, FreeContext>;
    Context state_;
    // A failed clone cannot be resumed. It stays unavailable to append and
    // finish, so the caller refuses the digest instead of hashing a suffix.
    [[nodiscard]] Context snapshot() const noexcept {
        if (!state_)
            return {};
        Context next(EVP_MD_CTX_new());
        if (!next || EVP_MD_CTX_copy_ex(next.get(), state_.get()) != 1)
            return {};
        return next;
    }

  public:
    std::uint64_t characters = 0;
    class Checkpoint {
        friend struct CacheDigest;
        Context state;
        std::uint64_t count;
        Checkpoint(Context copy, std::uint64_t n) noexcept
            : state(transfer::move(copy)), count(n) {}
    };
    [[nodiscard]] std::optional<Checkpoint> checkpoint() const noexcept {
        auto copy = snapshot();
        if (!copy)
            return {};
        return Checkpoint(transfer::move(copy), characters);
    }
    explicit CacheDigest(Checkpoint point) noexcept
        : state_(std::exchange(point.state, {})), characters(point.count) {}
    CacheDigest() noexcept = default;
    CacheDigest(CacheDigest const& source) noexcept
        : state_(source.snapshot()), characters(source.characters) {}
    CacheDigest(CacheDigest&&) noexcept = default;
    [[nodiscard]] bool initialize() noexcept {
        characters = 0;
        if (!state_)
            state_.reset(EVP_MD_CTX_new());
        if (state_ && EVP_DigestInit_ex(state_.get(), EVP_sha256(), nullptr) == 1)
            return true;
        state_.reset();
        return false;
    }
    void restore(CacheDigest const* checkpoint) noexcept {
        if (this == checkpoint)
            return;
        characters = checkpoint->characters;
        if (!checkpoint->state_) {
            state_.reset();
            return;
        }
        if (!state_)
            state_.reset(EVP_MD_CTX_new());
        if (state_ && EVP_MD_CTX_copy_ex(state_.get(), checkpoint->state_.get()) != 1)
            state_.reset();
    }
    [[nodiscard]] bool finish(unsigned char* hash) const noexcept {
        auto copy = snapshot();
        unsigned size = 0;
        return copy && EVP_DigestFinal_ex(copy.get(), hash, &size) == 1 &&
               size == SHA256_DIGEST_LENGTH;
    }
    [[nodiscard]] bool append(std::string_view bytes) noexcept {
        std::uint64_t chars = 0;
        for (char ch : bytes)
            chars += (static_cast<unsigned char>(ch) & 0xc0) != 0x80;
        if (!state_ || chars > std::numeric_limits<std::uint64_t>::max() - characters)
            return false;
        if (EVP_DigestUpdate(state_.get(), bytes.data(), bytes.size()) != 1) {
            state_.reset();
            return false;
        }
        characters += chars;
        return true;
    }
    [[nodiscard]] ShapeResult<std::string> hex() const {

        std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
        if (!finish(digest.data()))
            return failure(FailureKind::unavailable, Extent::not_submitted,
                           "cache boundary digest unavailable");
        constexpr char digits[] = "0123456789abcdef";
        std::string result;
        result.reserve(64);
        for (auto byte : digest) {
            result += digits[byte >> 4];
            result += digits[byte & 15];
        }
        return result;
    }
    [[nodiscard]] std::uint64_t token_estimate() const noexcept {
        return std::max<std::uint64_t>(1, characters / 4 + (characters % 4 != 0));
    }
};
inline Failure cache_digest_refused() {
    return failure(FailureKind::unavailable, Extent::not_submitted,
                   "cache boundary digest unavailable");
}
}
