#pragma once
#include "../include/pal_native/transfer.hpp"
#include <openssl/evp.h>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace pal::native_v1::model::canonical_json_digest {
enum class Code : unsigned { ok, invalid, crypto, conversion };
struct Digest {
    Code code = Code::invalid;
    std::string digest{};
};

// A one-shot canonical JSON byte sink. No intermediate JSON document is
// retained; the converter streams exact lexemes and decoded UTF-8 strings.
class Writer final {
    using Context = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
    Context context_{EVP_MD_CTX_new(), EVP_MD_CTX_free};
    bool valid_ = context_ && EVP_DigestInit_ex(context_.get(), EVP_sha256(), nullptr) == 1;

  public:
    bool valid() const noexcept {
        return valid_;
    }
    bool append(std::string_view bytes) noexcept {
        if (!valid_)
            return false;
        if (!bytes.empty() && EVP_DigestUpdate(context_.get(), bytes.data(), bytes.size()) != 1)
            valid_ = false;
        return valid_;
    }
    bool string(std::string_view value) noexcept {
        if (!append("\""))
            return false;
        std::size_t from = 0;
        constexpr char hex[] = "0123456789abcdef";
        for (std::size_t i = 0; i < value.size(); ++i) {
            auto ch = static_cast<unsigned char>(value[i]);
            char unicode[] = {'\\', 'u', '0', '0', hex[ch >> 4], hex[ch & 15]};
            auto escape = [](unsigned char byte, std::string_view unicode) -> std::string_view {
                switch (byte) {
                case '"':
                    return "\\\"";
                case '\\':
                    return "\\\\";
                case '\b':
                    return "\\b";
                case '\f':
                    return "\\f";
                case '\n':
                    return "\\n";
                case '\r':
                    return "\\r";
                case '\t':
                    return "\\t";
                default:
                    return byte < 0x20 ? unicode : std::string_view{};
                }
            }(ch, std::string_view(unicode, sizeof(unicode)));
            if (!escape.empty()) {
                if (!append(value.substr(from, i - from)) || !append(escape))
                    return false;
                from = i + 1;
            }
        }
        return append(value.substr(from)) && append("\"");
    }
    bool ascii_string(std::u32string_view value) noexcept {
        if (!append("\""))
            return false;
        auto escape = [this](char32_t code) {
            constexpr char hex[] = "0123456789abcdef";
            char escaped[] = {'\\',
                              'u',
                              hex[(code >> 12) & 15],
                              hex[(code >> 8) & 15],
                              hex[(code >> 4) & 15],
                              hex[code & 15]};
            return append(std::string_view(escaped, sizeof(escaped)));
        };
        for (auto code : value) {
            switch (code) {
            case '"':
                if (!append("\\\""))
                    return false;
                break;
            case '\\':
                if (!append("\\\\"))
                    return false;
                break;
            case '\b':
                if (!append("\\b"))
                    return false;
                break;
            case '\f':
                if (!append("\\f"))
                    return false;
                break;
            case '\n':
                if (!append("\\n"))
                    return false;
                break;
            case '\r':
                if (!append("\\r"))
                    return false;
                break;
            case '\t':
                if (!append("\\t"))
                    return false;
                break;
            default:
                if (code < 0x20 || (code >= 0x7f && code <= 0xffff)) {
                    if (!escape(code))
                        return false;
                } else if (code <= 0x7e) {
                    const char byte = static_cast<char>(code);
                    if (!append(std::string_view(&byte, 1)))
                        return false;
                } else if (code <= 0x10ffff) {
                    code -= 0x10000;
                    if (!escape(0xd800 + (code >> 10)) || !escape(0xdc00 + (code & 0x3ff)))
                        return false;
                } else
                    return false;
                break;
            }
        }
        return append("\"");
    }
    Digest finish() noexcept {
        std::array<unsigned char, 32> digest{};
        unsigned size{};
        if (!valid_ || EVP_DigestFinal_ex(context_.get(), digest.data(), &size) != 1 ||
            size != digest.size())
            return {Code::crypto};
        valid_ = false;
        constexpr char hex[] = "0123456789abcdef";
        std::string result;
        result.resize(digest.size() * 2);
        for (std::size_t i = 0; i < digest.size(); ++i) {
            result[2 * i] = hex[digest[i] >> 4];
            result[2 * i + 1] = hex[digest[i] & 15];
        }
        return {Code::ok, transfer::move(result)};
    }
};
}
