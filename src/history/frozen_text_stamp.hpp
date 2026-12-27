#pragma once
#include "../include/pal_native/transfer.hpp"
#include "prompt_context.hpp"
#include "table_outcome.hpp"

namespace pal::native_v1::history {
// The interpreter image supplies its version of the Unicode printability table.
// No Python string, mapping, or IR object is constructed on this path.
using StampPrintable = bool (*)(std::uint32_t) noexcept;
inline TableOutcome append_stamp_string(std::string* out, std::string const* text,
                                        StampPrintable printable) {
    char quote = text->find('\'') != text->npos && text->find('"') == text->npos ? '"' : '\'';
    *out += quote;
    constexpr char hex[] = "0123456789abcdef";
    std::size_t literal = 0;
    for (std::size_t i = 0; i < text->size(); ++i) {
        auto c = static_cast<unsigned char>((*text)[i]);
        if (c >= 32 && c < 127 && c != quote && c != '\\')
            continue;
        if (c >= 128) {
            if (!printable)
                return {TableCode::unsupported, "portable compact Unicode spelling required"};
            auto next = i;
            auto scalar = utf8::consume_scalar(*text, &next);
            if (!printable(scalar)) {
                out->append(*text, literal, i - literal);
                auto digits = scalar < 256 ? 2 : scalar < 65536 ? 4 : 8;
                *out += digits == 2 ? "\\x" : digits == 4 ? "\\u" : "\\U";
                for (int shift = 4 * (digits - 1); shift >= 0; shift -= 4)
                    *out += hex[(scalar >> shift) & 15];
                literal = next;
            }
            i = next - 1;
            continue;
        }
        out->append(*text, literal, i - literal);
        literal = i + 1;
        if (c == '\n')
            *out += "\\n";
        else if (c == '\t')
            *out += "\\t";
        else if (c == '\r')
            *out += "\\r";
        else if (c < 32 || c == 127) {
            *out += "\\x";
            *out += hex[c >> 4];
            *out += hex[c & 15];
        } else {
            *out += '\\';
            *out += static_cast<char>(c);
        }
    }
    out->append(*text, literal, std::string::npos);
    *out += quote;
    return {};
}
inline TableOutcome append_stamp_json(std::string* out, ir::Json const* value,
                                      StampPrintable printable) {
    if (value->is_string())
        return append_stamp_string(out, &(value->get_ref<std::string const&>()), printable);
    if (value->is_object()) {
        *out += "mappingproxy({";
        for (auto it = value->begin(); it != value->end(); ++it) {
            if (it != value->begin())
                *out += ", ";
            if (auto status = append_stamp_string(out, &it.key(), printable); !status)
                return status;
            *out += ": ";
            if (auto status = append_stamp_json(out, &*it, printable); !status)
                return status;
        }
        *out += "})";
    } else if (value->is_array()) {
        *out += '(';
        for (auto it = value->begin(); it != value->end(); ++it) {
            if (it != value->begin())
                *out += ", ";
            if (auto status = append_stamp_json(out, &*it, printable); !status)
                return status;
        }
        if (value->size() == 1)
            *out += ',';
        *out += ')';
    } else if (value->is_boolean())
        *out += value->get<bool>() ? "True" : "False";
    else if (value->is_null())
        *out += "None";
    else if (value->is_number_unsigned())
        *out += std::to_string(value->get<std::uint64_t>());
    else if (value->is_number_integer())
        *out += std::to_string(value->get<std::int64_t>());
    else
        return {TableCode::unsupported, "portable compact number spelling required"};
    return {};
}
inline TableOutcome append_text_stamp(std::string* lines, std::string* scratch,
                                      ir::Message const* message, StampPrintable printable) {
    if (message->state != ir::State::complete ||
        message->prompt_region != ir::Region::unspecified ||
        message->instruction_scope != ir::Scope::persistent || message->replay ||
        (!printable && !message->metadata.empty()) || message->parts.size() != 1)
        return {TableCode::unsupported, "portable compact message spelling required"};
    auto* part = std::get_if<ir::Text>(&message->parts.front());
    if (!part)
        return {TableCode::unsupported, "portable compact part spelling required"};
    scratch->clear();
    switch (message->role) {
    case ir::Role::user:
        scratch->assign("user");
        break;
    case ir::Role::assistant:
        scratch->assign("assistant");
        break;
    case ir::Role::system:
        scratch->assign("system");
        break;
    case ir::Role::developer:
        scratch->assign("developer");
        break;
    case ir::Role::tool:
        scratch->assign("tool");
        break;
    }
    *scratch += "|complete|(TextPartIR(text=";
    if (auto status = append_stamp_string(scratch, &part->text, printable); !status)
        return status;
    *scratch += "),)|";
    *scratch += message->semantic_kind;
    *scratch += "|unspecified|None|";
    if (message->metadata.empty())
        *scratch += "mappingproxy({})";
    else if (auto status = append_stamp_json(scratch, &message->metadata, printable); !status)
        return status;
    *scratch += "|persistent";
    auto hashed = prompt_context::digest(*scratch);
    if (std::holds_alternative<prompt_context::Failure>(hashed))
        return {TableCode::plan,
                std::get<prompt_context::Failure>(transfer::move(hashed)).diagnostic};
    *lines += '\n';
    *lines += message->message_id;
    *lines += ':';
    *lines += std::get<std::string>(hashed);
    return {};
}
}
