#pragma once
#include "../include/pal_native/transfer.hpp"
#include "pal_native/json_values.hpp"
#include <charconv>
#include <limits>
#include <algorithm>
#include <cmath>

// Provider-independent estimator of the existing Python budget contract.
// It counts the exact ensure_ascii=False default JSON representation,
// without making an intermediate replay or argument string.
namespace pal::native_v1::model::budget {
struct Size {
    std::uint64_t chars = 0, native_tokens = 0;
    bool image = false, native_window = false;
};
inline ir::Error limit() noexcept {
    return {ir::ErrorKind::limit, "native budget measure overflow"};
}
inline ir::Error schema(std::string_view diagnostic) noexcept {
    return {ir::ErrorKind::schema, diagnostic};
}
inline bool add(std::uint64_t* a, std::uint64_t b) noexcept {
    if (b > std::numeric_limits<std::uint64_t>::max() - *a)
        return false;
    *a += b;
    return true;
}
inline ir::Status sum(Size* a, Size b) noexcept {
    if (b.chars > std::numeric_limits<std::uint64_t>::max() - a->chars ||
        b.native_tokens > std::numeric_limits<std::uint64_t>::max() - a->native_tokens)
        return limit();
    a->chars += b.chars;
    a->native_tokens += b.native_tokens;
    a->image = a->image || b.image;
    a->native_window = a->native_window || b.native_window;
    return {};
}
inline ir::Result<std::uint64_t> token_count(Size size, bool nonempty) noexcept {
    if (!nonempty)
        return std::uint64_t{0};
    if (!add(&size.native_tokens, size.chars / 4 + (size.chars % 4 != 0)))
        return limit();
    return std::max<std::uint64_t>(1, size.native_tokens);
}
inline ir::Result<std::uint64_t> unicode_length(std::string_view text) noexcept {
    if (!ir::valid_utf8(text))
        return schema("invalid budget UTF-8");
    std::uint64_t n = 0;
    for (char c : text)
        if ((static_cast<unsigned char>(c) & 0xc0) != 0x80)
            ++n;
    return n;
}
inline ir::Result<std::uint64_t> string_json_bytes(std::string_view text) noexcept {
    if (!ir::valid_utf8(text))
        return schema("invalid budget UTF-8");
    std::uint64_t n = 2;
    for (char raw_byte : text) {
        auto c = static_cast<unsigned char>(raw_byte);
        auto amount =
            c == '"' || c == '\\' || c == '\b' || c == '\t' || c == '\n' || c == '\f' || c == '\r'
                ? 2u
            : c < 0x20 ? 6u
                       : 1u;
        if (!add(&n, amount))
            return limit();
    }
    return n;
}
template <class T> inline std::uint64_t decimal_bytes(T value) noexcept {
    char buffer[32];
    auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    return static_cast<std::uint64_t>(result.ptr - buffer);
}
inline ir::Result<std::uint64_t> python_float_bytes(double value) noexcept {
    if (!std::isfinite(value))
        return schema("nonfinite budget number");
    // Shortest correctly round-tripping decimal, then Python's fixed vs
    // scientific display convention. Python displays a decimal '.0' for an
    // integral float in the fixed range [-4, 16).
    bool negative = std::signbit(value);
    if (value == 0)
        return std::uint64_t(negative ? 4 : 3);
    char buffer[64];
    auto result = std::to_chars(buffer, buffer + sizeof(buffer), std::abs(value),
                                std::chars_format::scientific);
    if (result.ec != std::errc{})
        return limit();
    std::string_view rendered(buffer, result.ptr);
    auto e = rendered.find('e');
    if (e == rendered.npos)
        return schema("invalid budget float representation");
    auto exponent_text = rendered.substr(e + 1);
    if (exponent_text.empty())
        return schema("invalid budget float exponent");
    bool exponent_negative = exponent_text.front() == '-';
    if (exponent_text.front() == '+' || exponent_negative)
        exponent_text.remove_prefix(1);
    int exponent = 0;
    auto parsed = std::from_chars(exponent_text.data(), exponent_text.data() + exponent_text.size(),
                                  exponent);
    if (parsed.ec != std::errc{} || parsed.ptr != exponent_text.data() + exponent_text.size())
        return schema("invalid budget float exponent");
    if (exponent_negative)
        exponent = -exponent;
    auto digits = e - (rendered.substr(0, e).find('.') != rendered.npos);
    std::uint64_t length = negative ? 1 : 0;
    if (exponent >= -4 && exponent < 16) {
        if (exponent < 0)
            length += 2 + std::uint64_t(-exponent - 1) + digits;
        else {
            auto integral = std::uint64_t(exponent + 1);
            length += digits <= integral ? integral + 2 : digits + 1;
        }
    } else
        length += digits + (digits > 1 ? 1 : 0) + 2 +
                  std::max<std::uint64_t>(2, decimal_bytes(std::abs(exponent)));
    return length;
}
inline ir::Result<std::uint64_t> json_bytes(ir::Json const* value, std::size_t depth) noexcept {
    if (depth >= 128)
        return ir::Error{ir::ErrorKind::limit, "native budget JSON depth"};
    if (value->is_string())
        return string_json_bytes(value->get_ref<std::string const&>());
    if (value->is_number_unsigned())
        return decimal_bytes(value->get<std::uint64_t>());
    if (value->is_number_integer())
        return decimal_bytes(value->get<std::int64_t>());
    if (value->is_number_float())
        return python_float_bytes(value->get<double>());
    if (value->is_null())
        return std::uint64_t{4};
    if (value->is_boolean())
        return std::uint64_t(value->get<bool>() ? 4 : 5);
    if (!value->is_object() && !value->is_array())
        return schema("invalid budget JSON value");
    std::uint64_t n = 2;
    bool first = true;
    for (auto it = value->begin(); it != value->end(); ++it) {
        if (!first && !add(&n, 2))
            return limit();
        first = false;
        if (value->is_object()) {
            auto key = string_json_bytes(it.key());
            if (std::holds_alternative<ir::Error>(key))
                return std::get<ir::Error>(transfer::move(key));
            if (!add(&n, std::get<0>(key)) || !add(&n, 2))
                return limit();
        }
        auto child = json_bytes(&*it, depth + 1);
        if (std::holds_alternative<ir::Error>(child))
            return std::get<ir::Error>(transfer::move(child));
        if (!add(&n, std::get<0>(child)))
            return limit();
    }
    return n;
}
inline ir::Result<std::uint64_t> json_bytes(ir::Json const* value) noexcept {
    return json_bytes(value, 0);
}

inline ir::Result<Size> measure_message(ir::MessageView message) noexcept {
    Size result;
    result.image = std::ranges::find(message.parts, ir::Part{ir::Image{}}.index(),
                                     &ir::Part::index) != message.parts.end();
    if (message.replay)
        return message.read_replay([has_image = result.image](
                                       ir::Replay const* replay) -> ir::Result<Size> {
            Size measured;
            measured.image = has_image;
            auto const* payload = &replay->payload;
            if (auto marker = payload->find("_pal_compaction"); marker != payload->end()) {
                measured.native_window = true;
                if (!marker->is_object())
                    return schema("invalid budget compact marker");
                auto bound = marker->find("input_token_upper_bound");
                if (bound == marker->end())
                    return measured;
                if (bound->is_number_unsigned())
                    measured.native_tokens = bound->get<std::uint64_t>();
                else if (bound->is_number_integer() && bound->get<std::int64_t>() >= 0)
                    measured.native_tokens = static_cast<std::uint64_t>(bound->get<std::int64_t>());
                else
                    return schema("invalid compact input token bound");
                return measured;
            }
            auto chars = json_bytes(payload);
            if (std::holds_alternative<ir::Error>(chars))
                return std::get<ir::Error>(transfer::move(chars));
            measured.chars = std::get<0>(chars);
            return measured;
        });
    result.chars = 16;
    for (auto part = message.parts.begin(); part != message.parts.end(); ++part) {
        if (auto* text = std::get_if<ir::Text>(&*part)) {
            if (!ir::valid_utf8(text->text))
                return schema("invalid budget UTF-8");
            if (!add(&result.chars, text->text.size()))
                return limit();
        } else if (auto* reason = std::get_if<ir::Reasoning>(&*part)) {
            if (!ir::valid_utf8(reason->text))
                return schema("invalid budget UTF-8");
            if (!add(&result.chars, reason->text.size()))
                return limit();
        } else if (auto* tool = std::get_if<ir::ToolResult>(&*part)) {
            if (!ir::valid_utf8(tool->content))
                return schema("invalid budget UTF-8");
            if (!add(&result.chars, tool->content.size()))
                return limit();
        } else if (std::holds_alternative<ir::Image>(*part)) {
            if (!add(&result.native_tokens, 2048))
                return limit();
        } else if (auto* call = std::get_if<ir::ToolCall>(&*part)) {
            auto name = unicode_length(call->name);
            if (std::holds_alternative<ir::Error>(name))
                return std::get<ir::Error>(transfer::move(name));
            auto args = json_bytes(&call->arguments);
            if (std::holds_alternative<ir::Error>(args))
                return std::get<ir::Error>(transfer::move(args));
            if (!add(&result.chars, std::get<0>(name)) || !add(&result.chars, std::get<0>(args)))
                return limit();
        }
    }
    return result;
}
inline ir::Result<Size> measure_tools(std::span<ir::ToolDefinition const> tools,
                                      std::string_view instructions) noexcept {
    if (!ir::valid_utf8(instructions))
        return schema("invalid budget UTF-8");
    Size result{instructions.size(), 0, false, false};
    for (auto tool = tools.begin(); tool != tools.end(); ++tool) {
        auto name = unicode_length(tool->name);
        if (std::holds_alternative<ir::Error>(name))
            return std::get<ir::Error>(transfer::move(name));
        auto desc = unicode_length(tool->description);
        if (std::holds_alternative<ir::Error>(desc))
            return std::get<ir::Error>(transfer::move(desc));
        auto json = json_bytes(&tool->input_schema);
        if (std::holds_alternative<ir::Error>(json))
            return std::get<ir::Error>(transfer::move(json));
        if (!add(&result.chars, std::get<0>(name)) || !add(&result.chars, std::get<0>(desc)) ||
            !add(&result.chars, std::get<0>(json)))
            return limit();
    }
    return result;
}
inline bool user_boundary(ir::MessageView message) noexcept {
    return message.role == ir::Role::user || message.role == ir::Role::tool;
}
inline ir::Result<Size> measure_messages(ir::MessageBatch const* messages) noexcept {
    if (!*messages)
        return schema("missing native budget batch");
    std::size_t last_user = 0;
    for (std::size_t i = 0; i < (*messages)->size(); ++i)
        if (user_boundary(ir::MessageRange(*messages)[i]))
            last_user = i;
    Size result;
    for (std::size_t i = 0; i < (*messages)->size(); ++i) {
        auto message = ir::MessageRange(*messages)[i];
        if (i < last_user && message.instruction_scope == ir::Scope::next_user_message)
            continue;
        auto measured = measure_message(message);
        if (std::holds_alternative<ir::Error>(measured))
            return std::get<ir::Error>(transfer::move(measured));
        if (sum(&result, std::get<0>(measured)))
            return limit();
    }
    return result;
}
inline ir::Result<std::uint64_t> estimate(ir::Request const* request) noexcept {
    // Split requests are admitted through the separate exact recipe ledger,
    // never measured as R alone.
    if (request->has_prefix())
        return schema("split budget requires exact recipe");
    auto messages = measure_messages(&request->messages);
    if (std::holds_alternative<ir::Error>(messages))
        return std::get<ir::Error>(transfer::move(messages));
    auto tools =
        measure_tools(ir::tool_definitions(&request->tools), request->request_instructions);
    if (std::holds_alternative<ir::Error>(tools))
        return std::get<ir::Error>(transfer::move(tools));
    auto total = std::get<0>(messages);
    if (sum(&total, std::get<0>(tools)))
        return limit();
    return token_count(total, true);
}
}
