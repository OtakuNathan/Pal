#include "legacy_display.hpp"
#include "archive_json.hpp"
#include "record_limits.hpp"
#include "../include/pal_native/transfer.hpp"
#include <algorithm>
#include <nlohmann/json.hpp>
#include <utility>
#include "pal_native/text_trim.hpp"
#include <array>
#include <charconv>
#include <cmath>
#include <locale.h>
#include <map>

namespace pal::native_v1::persistence::legacy_display {
namespace {
namespace grammar = archive_json;
using Json = nlohmann::ordered_json;
#include "identity_printable.inc"
class Decoder {
    grammar::Cursor cursor_;
    std::size_t nodes_{};

    std::optional<std::string> string() {
        auto first = cursor_.offset;
        if (!cursor_.string_end())
            return {};
        auto parsed =
            Json::parse(cursor_.value.substr(first, cursor_.offset - first), nullptr, false);
        auto* text = parsed.get_ptr<std::string*>();
        if (!text)
            return {};
        return std::exchange(*text, {});
    }

    // Build the unpublished tree in place. A failed parse discards the root.
    bool value(unsigned depth, Node* out) {
        cursor_.space();
        auto source = cursor_.value;
        if (cursor_.offset == source.size() || depth > 128 || ++nodes_ > persistence::max_nodes)
            return false;
        out->first = cursor_.offset;
        auto ch = source[cursor_.offset];
        if (ch == '"') {
            auto decoded = string();
            if (!decoded)
                return false;
            out->kind = Kind::string;
            out->text.assign(*transfer::move(decoded));
        } else if (ch == '{' || ch == '[') {
            bool object = ch == '{';
            out->kind = object ? Kind::object : Kind::array;
            ++cursor_.offset;
            char close = object ? '}' : ']';
            cursor_.space();
            std::map<std::string, std::size_t> index;
            if (cursor_.offset == source.size())
                return false;
            if (source[cursor_.offset] == close)
                ++cursor_.offset;
            else
                for (;;) {
                    auto child = out->children.size();
                    if (object) {
                        auto key = string();
                        if (!key)
                            return false;
                        cursor_.space();
                        if (cursor_.offset == source.size() || source[cursor_.offset++] != ':')
                            return false;
                        auto [at, inserted] = index.emplace(*key, child);
                        if (inserted)
                            out->keys.push_back(*transfer::move(key));
                        else {
                            // Python's JSON loader keeps the first key position and last value.
                            child = at->second;
                            auto* prior = &out->children[child];
                            prior->text.clear();
                            prior->keys.clear();
                            prior->children.clear();
                        }
                    }
                    if (child == out->children.size())
                        out->children.emplace_back();
                    if (!value(depth + 1, &out->children[child]))
                        return false;
                    cursor_.space();
                    if (cursor_.offset == source.size())
                        return false;
                    auto next = source[cursor_.offset++];
                    if (next == close)
                        break;
                    if (next != ',')
                        return false;
                    cursor_.space();
                }
        } else {
            out->kind = Kind::constant;
            if (cursor_.literal("true"))
                out->text.assign("True");
            else if (cursor_.literal("false"))
                out->text.assign("False");
            else if (cursor_.literal("null"))
                out->text.assign("None");
            else if (cursor_.literal("NaN"))
                out->text.assign("nan");
            else if (cursor_.literal("Infinity"))
                out->text.assign("inf");
            else if (cursor_.literal("-Infinity"))
                out->text.assign("-inf");
            else {
                out->kind = Kind::number;
                if (!cursor_.number_end())
                    return false;
            }
        }
        out->last = cursor_.offset;
        return true;
    }

  public:
    explicit Decoder(std::string_view source) : cursor_{source} {}
    std::optional<Node> parse() {
        if (cursor_.value.empty() || cursor_.value.size() > persistence::max_record)
            return {};
        Node root;
        if (!value(0, &root))
            return {};
        cursor_.space();
        if (cursor_.offset != cursor_.value.size())
            return {};
        return root;
    }
};
bool printable(std::uint32_t c) {
    auto at = std::upper_bound(std::begin(printable_ranges), std::end(printable_ranges), c,
                               [](auto n, auto range) { return n < range.first; });
    return at != std::begin(printable_ranges) && c <= std::prev(at)->second;
}
struct Writer {
    std::string out;
    void quote(std::string_view value) {
        char mark = value.find('\'') != value.npos && value.find('"') == value.npos ? '"' : '\'';
        out += mark;
        constexpr char hex[] = "0123456789abcdef";
        for (std::size_t i = 0; i < value.size();) {
            auto start = i;
            auto first = static_cast<unsigned char>(value[i++]);
            std::uint32_t scalar = first;
            if (first >= 0x80) {
                unsigned extent = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
                scalar = first & (extent == 1 ? 0x1f : extent == 2 ? 0x0f : 0x07);
                for (unsigned n = 0; n < extent; ++n)
                    scalar = (scalar << 6) | (static_cast<unsigned char>(value[i++]) & 0x3f);
            }
            if (scalar == static_cast<unsigned char>(mark) || scalar == '\\') {
                out += '\\';
                out += static_cast<char>(scalar);
            } else if (scalar == '\n')
                out += "\\n";
            else if (scalar == '\r')
                out += "\\r";
            else if (scalar == '\t')
                out += "\\t";
            else if (printable(scalar))
                out.append(value.substr(start, i - start));
            else {
                unsigned digits = scalar <= 0xff ? 2 : scalar <= 0xffff ? 4 : 8;
                out += digits == 2 ? "\\x" : digits == 4 ? "\\u" : "\\U";
                for (unsigned n = digits; n; --n)
                    out += hex[(scalar >> ((n - 1) * 4)) & 15];
            }
        }
        out += mark;
    }
    static std::optional<std::string> number(std::string_view raw) {
        if (raw.find_first_of(".eE") == raw.npos)
            return raw == "-0" ? std::string("0") : std::string(raw);
        std::string lexical(raw);
        auto locale = newlocale(LC_NUMERIC_MASK, "C", nullptr);
        if (!locale)
            return {};
        char* end = nullptr;
        auto value = strtod_l(lexical.c_str(), &end, locale);
        freelocale(locale);
        if (end != lexical.data() + lexical.size())
            return {};
        if (std::isinf(value))
            return value < 0 ? std::string("-inf") : std::string("inf");
        if (value == 0)
            return std::signbit(value) ? std::string("-0.0") : std::string("0.0");
        std::array<char, 64> buffer{};
        auto converted = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value,
                                       std::chars_format::general);
        if (converted.ec != std::errc{})
            return {};
        std::string_view result(buffer.data(),
                                static_cast<std::size_t>(converted.ptr - buffer.data()));
        std::string out;
        if (result.starts_with('-')) {
            out += '-';
            result.remove_prefix(1);
        }
        auto e = result.find_first_of("eE");
        auto mantissa = result.substr(0, e);
        int exponent = 0;
        if (e != result.npos) {
            auto field = result.substr(e + 1);
            if (field.starts_with('+'))
                field.remove_prefix(1);
            auto parsed = std::from_chars(field.data(), field.data() + field.size(), exponent);
            if (parsed.ec != std::errc{} || parsed.ptr != field.data() + field.size())
                return {};
        }
        auto dot = mantissa.find('.');
        auto before = dot == mantissa.npos ? mantissa.size() : dot;
        std::string digits;
        for (char c : mantissa)
            if (c != '.')
                digits += c;
        auto nonzero = digits.find_first_not_of('0');
        if (nonzero == digits.npos)
            return out + "0.0";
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
                auto split = static_cast<std::size_t>(position);
                out.append(digits, 0, split);
                out += '.';
                out.append(digits, split);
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
        return out;
    }
    bool render_impl(Node const* node, std::string_view input, bool nested) {
        if (node->first > node->last || node->last > input.size() ||
            (node->kind == Kind::object && node->keys.size() != node->children.size()))
            return false;
        switch (node->kind) {
        case Kind::string:
            if (nested)
                quote(node->text);
            else
                out += text::strip(node->text);
            return true;
        case Kind::constant:
            out += node->text;
            return true;
        case Kind::number: {
            auto formatted = number(input.substr(node->first, node->last - node->first));
            if (!formatted)
                return false;
            out += *formatted;
            return true;
        }
        case Kind::array:
        case Kind::object: {
            bool object = node->kind == Kind::object;
            out += object ? '{' : '[';
            for (std::size_t i = 0; i < node->children.size(); ++i) {
                if (i)
                    out += ", ";
                if (object) {
                    quote(node->keys[i]);
                    out += ": ";
                }
                if (!render_impl(&node->children[i], input, true))
                    return false;
            }
            out += object ? '}' : ']';
            return true;
        }
        }
        return false;
    }
    bool canonical_impl(Node const* node, std::string_view input) {
        switch (node->kind) {
        case Kind::string:
            out += Json(node->text).dump();
            return true;
        case Kind::constant:
            out.append(input.substr(node->first, node->last - node->first));
            return true;
        case Kind::number: {
            auto formatted = number(input.substr(node->first, node->last - node->first));
            if (!formatted)
                return false;
            if (*formatted == "inf")
                out += "Infinity";
            else if (*formatted == "-inf")
                out += "-Infinity";
            else
                out += *formatted;
            return true;
        }
        case Kind::array:
        case Kind::object: {
            bool object = node->kind == Kind::object;
            out += object ? '{' : '[';
            std::vector<std::size_t> indices(node->children.size());
            for (std::size_t i = 0; i < indices.size(); ++i)
                indices[i] = i;
            if (object)
                std::sort(indices.begin(), indices.end(),
                          [node](auto a, auto b) { return node->keys[a] < node->keys[b]; });
            bool first = true;
            for (auto index : indices) {
                if (!first)
                    out += ',';
                first = false;
                if (object) {
                    out += Json(node->keys[index]).dump();
                    out += ':';
                }
                if (!canonical_impl(&node->children[index], input))
                    return false;
            }
            out += object ? '}' : ']';
            return true;
        }
        }
        return false;
    }
};
}
std::optional<std::string> canonical_json(std::string_view source) {
    auto root = Decoder(source).parse();
    if (!root)
        return {};
    Writer writer;
    writer.out.reserve(source.size());
    if (!writer.canonical_impl(&*root, source))
        return {};
    return transfer::move(writer).out;
}
std::optional<Node> parse(std::string_view source) {
    return Decoder(source).parse();
}
std::optional<std::string> Node::render(std::string_view source) const {
    Writer writer;
    if (!writer.render_impl(this, source, false))
        return {};
    return transfer::move(writer).out;
}
std::optional<std::string> display(std::string source) {
    auto parsed = parse(source);
    if (!parsed)
        return {};
    return parsed->render(source);
}
}
