#pragma once

#include "../include/pal_native/transfer.hpp"
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace pal::native_v1::detail::json {

struct JsonValue;
using JsonArray = std::vector<JsonValue>;
using JsonObject = std::vector<std::pair<std::string, JsonValue>>;

struct JsonValue {
    std::variant<std::nullptr_t, bool, std::int64_t, double, std::string, JsonArray, JsonObject>
        content;
};

inline void append_utf8(std::string* out, std::uint32_t code_point) {
    if (code_point <= 0x7FU) {
        out->push_back(static_cast<char>(code_point));
    } else if (code_point <= 0x7FFU) {
        out->push_back(static_cast<char>(0xC0U | (code_point >> 6U)));
        out->push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
    } else if (code_point <= 0xFFFFU) {
        out->push_back(static_cast<char>(0xE0U | (code_point >> 12U)));
        out->push_back(static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU)));
        out->push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
    } else {
        out->push_back(static_cast<char>(0xF0U | (code_point >> 18U)));
        out->push_back(static_cast<char>(0x80U | ((code_point >> 12U) & 0x3FU)));
        out->push_back(static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU)));
        out->push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
    }
}

inline bool is_digit(char character) noexcept {
    return character >= '0' && character <= '9';
}

// Strict RFC 8259 parser: one value, no trailing content, bounded depth.
class JsonParser {
  public:
    explicit JsonParser(std::string_view text) : text_(text) {}

    std::optional<JsonValue> document() {
        JsonValue value;
        if (!parse_value(&value, 0)) {
            return std::nullopt;
        }
        skip_space();
        if (position_ != text_.size()) {
            return std::nullopt;
        }
        return value;
    }

  private:
    static constexpr std::size_t kMaxDepth = 64;

    void skip_space() noexcept {
        while (position_ < text_.size()) {
            auto const character = text_[position_];
            if (character != ' ' && character != '\t' && character != '\n' && character != '\r') {
                break;
            }
            ++position_;
        }
    }

    bool consume(std::string_view spelled) noexcept {
        if (text_.substr(position_, spelled.size()) != spelled) {
            return false;
        }
        position_ += spelled.size();
        return true;
    }

    bool parse_value(JsonValue* out, std::size_t depth) {
        skip_space();
        if (position_ >= text_.size() || depth > kMaxDepth) {
            return false;
        }
        switch (text_[position_]) {
        case '{':
            return parse_object(out, depth);
        case '[':
            return parse_array(out, depth);
        case '"': {
            std::string text;
            if (!parse_string(&text)) {
                return false;
            }
            out->content.emplace<std::string>(transfer::move(text));
            return true;
        }
        case 't':
            if (!consume("true"))
                return false;
            out->content.emplace<bool>(true);
            return true;
        case 'f':
            if (!consume("false"))
                return false;
            out->content.emplace<bool>(false);
            return true;
        case 'n':
            if (!consume("null"))
                return false;
            out->content.emplace<std::nullptr_t>(std::nullptr_t{});
            return true;
        default:
            return parse_number(out);
        }
    }

    bool parse_object(JsonValue* out, std::size_t depth) {
        ++position_; // '{'
        JsonObject object;
        skip_space();
        if (position_ < text_.size() && text_[position_] == '}') {
            ++position_;
            out->content.emplace<JsonObject>(transfer::move(object));
            return true;
        }
        while (true) {
            skip_space();
            std::string key;
            if (position_ >= text_.size() || text_[position_] != '"' || !parse_string(&key)) {
                return false;
            }
            skip_space();
            if (position_ >= text_.size() || text_[position_] != ':') {
                return false;
            }
            ++position_;
            JsonValue value;
            if (!parse_value(&value, depth + 1)) {
                return false;
            }
            object.emplace_back(transfer::move(key), transfer::move(value));
            skip_space();
            if (position_ >= text_.size()) {
                return false;
            }
            if (text_[position_] == ',') {
                ++position_;
                continue;
            }
            if (text_[position_] == '}') {
                ++position_;
                out->content.emplace<JsonObject>(transfer::move(object));
                return true;
            }
            return false;
        }
    }

    bool parse_array(JsonValue* out, std::size_t depth) {
        ++position_; // '['
        JsonArray items;
        skip_space();
        if (position_ < text_.size() && text_[position_] == ']') {
            ++position_;
            out->content.emplace<JsonArray>(transfer::move(items));
            return true;
        }
        while (true) {
            JsonValue value;
            if (!parse_value(&value, depth + 1)) {
                return false;
            }
            items.push_back(transfer::move(value));
            skip_space();
            if (position_ >= text_.size()) {
                return false;
            }
            if (text_[position_] == ',') {
                ++position_;
                continue;
            }
            if (text_[position_] == ']') {
                ++position_;
                out->content.emplace<JsonArray>(transfer::move(items));
                return true;
            }
            return false;
        }
    }

    bool parse_string(std::string* out) {
        ++position_; // opening quote
        while (position_ < text_.size()) {
            auto const character = static_cast<unsigned char>(text_[position_]);
            if (character == '"') {
                ++position_;
                return true;
            }
            if (character < 0x20U) {
                return false;
            }
            if (character != '\\') {
                out->push_back(static_cast<char>(character));
                ++position_;
                continue;
            }
            ++position_;
            if (position_ >= text_.size()) {
                return false;
            }
            switch (text_[position_]) {
            case '"':
                out->push_back('"');
                break;
            case '\\':
                out->push_back('\\');
                break;
            case '/':
                out->push_back('/');
                break;
            case 'b':
                out->push_back('\b');
                break;
            case 'f':
                out->push_back('\f');
                break;
            case 'n':
                out->push_back('\n');
                break;
            case 'r':
                out->push_back('\r');
                break;
            case 't':
                out->push_back('\t');
                break;
            case 'u': {
                auto const high = parse_hex4();
                if (!high.has_value()) {
                    return false;
                }
                std::uint32_t code_point = *high;
                if (code_point >= 0xD800U && code_point <= 0xDBFFU) {
                    if (!consume("\\u")) {
                        return false;
                    }
                    auto const low = parse_hex4();
                    if (!low.has_value() || *low < 0xDC00U || *low > 0xDFFFU) {
                        return false;
                    }
                    code_point = 0x10000U + ((code_point - 0xD800U) << 10U) + (*low - 0xDC00U);
                } else if (code_point >= 0xDC00U && code_point <= 0xDFFFU) {
                    return false;
                }
                append_utf8(out, code_point);
                continue;
            }
            default:
                return false;
            }
            ++position_;
        }
        return false;
    }

    std::optional<std::uint32_t> parse_hex4() noexcept {
        ++position_; // 'u'
        if (position_ + 4U > text_.size()) {
            return std::nullopt;
        }
        std::uint32_t value = 0;
        for (int digit_index = 0; digit_index < 4; ++digit_index) {
            auto const character = text_[position_++];
            std::uint32_t digit = 0;
            if (character >= '0' && character <= '9') {
                digit = static_cast<std::uint32_t>(character - '0');
            } else if (character >= 'a' && character <= 'f') {
                digit = static_cast<std::uint32_t>(character - 'a') + 10U;
            } else if (character >= 'A' && character <= 'F') {
                digit = static_cast<std::uint32_t>(character - 'A') + 10U;
            } else {
                return std::nullopt;
            }
            value = value * 16U + digit;
        }
        return value;
    }

    bool parse_number(JsonValue* out) {
        auto const start = position_;
        if (position_ < text_.size() && text_[position_] == '-') {
            ++position_;
        }
        if (position_ >= text_.size()) {
            return false;
        }
        if (text_[position_] == '0') {
            ++position_;
        } else if (text_[position_] >= '1' && text_[position_] <= '9') {
            while (position_ < text_.size() && is_digit(text_[position_])) {
                ++position_;
            }
        } else {
            return false;
        }
        bool integral = true;
        if (position_ < text_.size() && text_[position_] == '.') {
            integral = false;
            ++position_;
            if (position_ >= text_.size() || !is_digit(text_[position_])) {
                return false;
            }
            while (position_ < text_.size() && is_digit(text_[position_])) {
                ++position_;
            }
        }
        if (position_ < text_.size() && (text_[position_] == 'e' || text_[position_] == 'E')) {
            integral = false;
            ++position_;
            if (position_ < text_.size() && (text_[position_] == '+' || text_[position_] == '-')) {
                ++position_;
            }
            if (position_ >= text_.size() || !is_digit(text_[position_])) {
                return false;
            }
            while (position_ < text_.size() && is_digit(text_[position_])) {
                ++position_;
            }
        }
        auto const token = text_.substr(start, position_ - start);
        if (integral) {
            std::int64_t number = 0;
            auto const parsed = std::from_chars(token.data(), token.data() + token.size(), number);
            if (parsed.ec == std::errc{} && parsed.ptr == token.data() + token.size()) {
                out->content.emplace<std::int64_t>(number);
                return true;
            }
        }
        std::string const text(token);
        char* end = nullptr;
        double const number = std::strtod(text.c_str(), &end);
        if (end != text.c_str() + text.size() || !std::isfinite(number)) {
            return false;
        }
        out->content.emplace<double>(number);
        return true;
    }

    std::string_view text_;
    std::size_t position_ = 0;
};

inline void append_quoted(std::string* out, std::string_view text) {
    out->push_back('"');
    for (char const raw : text) {
        auto const byte = static_cast<unsigned char>(raw);
        switch (raw) {
        case '"':
            *out += "\\\"";
            break;
        case '\\':
            *out += "\\\\";
            break;
        case '\b':
            *out += "\\b";
            break;
        case '\f':
            *out += "\\f";
            break;
        case '\n':
            *out += "\\n";
            break;
        case '\r':
            *out += "\\r";
            break;
        case '\t':
            *out += "\\t";
            break;
        default:
            if (byte < 0x20U) {
                constexpr char kHex[] = "0123456789abcdef";
                *out += "\\u00";
                out->push_back(kHex[byte >> 4U]);
                out->push_back(kHex[byte & 0x0FU]);
            } else {
                out->push_back(raw);
            }
        }
    }
    out->push_back('"');
}

} // namespace pal::native_v1::detail::json
