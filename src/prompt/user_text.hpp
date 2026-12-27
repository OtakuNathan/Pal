#pragma once
#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/transfer.hpp"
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
            parts.emplace_back(std::get<std::string>(transfer::move(content)));
        return parts;
    }
    return std::get<UserTextParts>(transfer::move(content));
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
            if (!utf8::consume_whitespace(*a, &next))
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
        return a->empty() ? transfer::move(right) : transfer::move(left);
    }
    auto parts = user_parts(transfer::move(left));
    auto tail = user_parts(transfer::move(right));
    for (auto part : transfer::Drain{transfer::move(tail)})
        parts.push_back(transfer::move(part));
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
        std::optional<UserContent> content(std::exchange(input.rows[start].content, {}));
        while (i < input.rows.size() && input.rows[i].user) {
            auto merged = merge_user_content(*std::exchange(content, std::nullopt),
                                             std::exchange(input.rows[i++].content, {}));
            content.emplace(transfer::move(merged));
        }
        result.groups.push_back({i - start, transfer::move(content)});
    }
    return result;
}
}
