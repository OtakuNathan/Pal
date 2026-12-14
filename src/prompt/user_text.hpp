#pragma once
#include "../include/pal_native/utf8_whitespace.hpp"
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace pal::native_v1::prompt {
// Non-text parts are opaque author ordinals, not provider or tool data.
// Only consecutive user documents are coalesced; other roles are barriers.
using UserTextPart = std::variant<std::size_t, std::string>;
using UserTextParts = std::vector<UserTextPart>;
using UserContent = std::variant<std::string, UserTextParts>;
struct UserTextRow {
    bool user{};
    UserContent content;
};
struct UserTextInput {
    std::vector<UserTextRow> rows;
};
struct UserTextGroup {
    std::size_t count{};
    std::optional<UserContent> merged;
};
struct UserTextResult {
    std::vector<UserTextGroup> groups;
};
inline UserTextParts user_parts(UserContent content) {
    if (auto* text = std::get_if<std::string>(&content)) {
        UserTextParts parts;
        if (!text->empty())
            parts.emplace_back(std::move(*text));
        return parts;
    }
    return std::get<UserTextParts>(std::move(content));
}
inline UserContent merge_user_content(UserContent left, UserContent right) {
    auto* a = std::get_if<std::string>(&left);
    auto* b = std::get_if<std::string>(&right);
    if (a && b) {
        auto right_start = utf8::first_nonspace(*b);
        auto end = a->size();
        while (end) {
            auto scalar = end - 1;
            while (scalar && (static_cast<unsigned char>((*a)[scalar]) & 0xc0) == 0x80)
                --scalar;
            auto next = scalar;
            if (!utf8::consume_whitespace(*a, next))
                break;
            end = scalar;
        }
        if (end && right_start != b->size()) {
            a->resize(end);
            a->append("\n\n");
            a->append(*b, right_start, b->size() - right_start);
            return left;
        }
        // Preserve the historical exact blank-string rule (not truthiness
        // of the stripped text).
        return a->empty() ? std::move(right) : std::move(left);
    }
    auto parts = user_parts(std::move(left));
    auto tail = user_parts(std::move(right));
    for (auto& part : tail)
        parts.push_back(std::move(part));
    return parts;
}
inline UserTextResult normalize_user_text(UserTextInput input) {
    UserTextResult result;
    result.groups.reserve(input.rows.size());
    for (std::size_t i = 0; i < input.rows.size();) {
        auto start = i++;
        if (!input.rows[start].user || i == input.rows.size() || !input.rows[i].user) {
            result.groups.push_back({1, {}});
            continue;
        }
        auto content = std::move(input.rows[start].content);
        while (i < input.rows.size() && input.rows[i].user)
            content = merge_user_content(std::move(content), std::move(input.rows[i++].content));
        result.groups.push_back({i - start, std::move(content)});
    }
    return result;
}
}
