#pragma once
#include "shape_validation.hpp"
#include "wire_json.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <openssl/sha.h>

namespace pal::native_v1::model::shapes {

// Python's canonical sorted compact JSON is the cache boundary contract.
// For finite binary64 numbers, retain shortest round-trip digits and apply
// the Python repr fixed/exponent cutoffs (not the provider wire spelling).
inline ShapeStatus append_python_float(double value, std::string& out) {
    std::array<char, 64> buffer{};
    auto converted = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value,
                                   std::chars_format::general);
    if (converted.ec != std::errc{})
        return invalid_shape_request("cache boundary float spelling");
    std::string_view raw(buffer.data(), static_cast<std::size_t>(converted.ptr - buffer.data()));
    if (raw.starts_with('-')) {
        out += '-';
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
            return invalid_shape_request("cache boundary float exponent");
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
        out += "0.0";
        return {};
    }
    exponent += static_cast<int>(before) - 1 - static_cast<int>(nonzero);
    digits.erase(0, nonzero);
    while (digits.size() > 1 && digits.back() == '0')
        digits.pop_back();
    if (exponent >= -4 && exponent < 16) {
        auto position = exponent + 1;
        if (position <= 0) {
            out += "0.";
            out.append(static_cast<std::size_t>(-position), '0');
            out += digits;
        } else if (static_cast<std::size_t>(position) >= digits.size()) {
            out += digits;
            out.append(static_cast<std::size_t>(position) - digits.size(), '0');
            out += ".0";
        } else {
            out.append(digits, 0, static_cast<std::size_t>(position));
            out += '.';
            out.append(digits, static_cast<std::size_t>(position));
        }
    } else {
        out += digits.front();
        if (digits.size() > 1) {
            out += '.';
            out.append(digits, 1);
        }
        out += 'e';
        out += exponent < 0 ? '-' : '+';
        auto magnitude = std::to_string(exponent < 0 ? -exponent : exponent);
        if (magnitude.size() < 2)
            out += '0';
        out += magnitude;
    }
    return {};
}
inline ShapeStatus append_sorted_json(ir::Json const& value, std::string& out) {
    if (value.is_number_float())
        return append_python_float(value.get<double>(), out);
    if (value.is_object()) {
        std::vector<std::string_view> keys;
        keys.reserve(value.size());
        for (auto it = value.begin(); it != value.end(); ++it)
            keys.push_back(it.key());
        std::sort(keys.begin(), keys.end());
        out += '{';
        bool first = true;
        for (auto key : keys) {
            if (!first)
                out += ',';
            first = false;
            out += ir::Json(std::string(key)).dump();
            out += ':';
            auto member = value.find(key);
            if (auto error = append_sorted_json(*member, out))
                return error;
        }
        out += '}';
    } else if (value.is_array()) {
        out += '[';
        bool first = true;
        for (auto const& item : value) {
            if (!first)
                out += ',';
            first = false;
            if (auto error = append_sorted_json(item, out))
                return error;
        }
        out += ']';
    } else
        out += value.dump();
    return {};
}
inline ShapeResult<std::string> sorted_cache_json(ir::Json const& value) {
    if (auto error = validate_wire_json(value))
        return request_ir_failure(*error);
    std::string bytes;
    if (auto error = append_sorted_json(value, bytes))
        return std::move(*error);
    return bytes;
}
struct CacheDigest {
    // SHA256_CTX is a plain fixed-size state. Copies are independent snapshots;
    // no retained input bytes or allocator-backed EVP state are needed.
    SHA256_CTX state{};
    std::uint64_t characters = 0;
    [[nodiscard]] bool initialize() noexcept {
        return SHA256_Init(&state) == 1;
    }
    [[nodiscard]] bool append(std::string_view bytes) noexcept {
        std::uint64_t chars = 0;
        for (unsigned char ch : bytes)
            chars += (ch & 0xc0) != 0x80;
        if (chars > std::numeric_limits<std::uint64_t>::max() - characters ||
            SHA256_Update(&state, bytes.data(), bytes.size()) != 1)
            return false;
        characters += chars;
        return true;
    }
    [[nodiscard]] ShapeResult<std::string> hex() const {
        auto copy = state;
        std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
        if (SHA256_Final(digest.data(), &copy) != 1)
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
