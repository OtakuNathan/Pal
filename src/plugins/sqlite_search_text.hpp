#pragma once
#include "../include/pal_native/transfer.hpp"
#include "pal_native/text_trim.hpp"
#include "pal_native/utf8_validate.hpp"
#include "../detail/json.hpp"
#include <algorithm>
namespace pal::native_v1::memory::search_text {
struct Case {
    char32_t code, first, second;
    bool cased, ignored;
};
inline constexpr Case mapping[] = {
#include "search_case.inc"
};
inline Case lookup(char32_t ch) noexcept {
    auto pos = std::ranges::lower_bound(mapping, ch, {}, &Case::code);
    if (pos != std::end(mapping) && pos->code == ch)
        return *pos;
    return {ch, ch, 0, false, false};
}
inline std::optional<std::string> lower(std::string input) noexcept {
    auto points = utf8::points(input);
    if (!points)
        return {};
    bool preceding = false;
    std::string result;
    for (auto pos = points->begin(); pos != points->end(); ++pos) {
        auto item = lookup(*pos);
        if (item.code == 0x3a3 && preceding) {
            auto next = pos + 1;
            while (next != points->end() && lookup(*next).ignored)
                ++next;
            if (next == points->end() || !lookup(*next).cased)
                item.first = 0x3c2;
        }
        if (!item.ignored)
            preceding = item.cased;
        detail::json::append_utf8(&result, item.first);
        if (item.second)
            detail::json::append_utf8(&result, item.second);
    }
    return result;
}
inline std::string normalize(std::string_view value, bool topic) noexcept {
    std::string output, line;
    auto finish = [output = &output, line = &line] {
        auto part = text::strip(std::exchange(*line, {}));
        if (!part.empty()) {
            if (!output->empty())
                *output += ' ';
            *output += part;
        }
    };
    while (!value.empty()) {
        auto width = text::space_width(value);
        auto c = static_cast<unsigned char>(value.front());
        bool split = topic || (c >= 10 && c <= 13) || (c >= 28 && c <= 30) ||
                     value.starts_with("\xc2\x85") || value.starts_with("\xe2\x80\xa8") ||
                     value.starts_with("\xe2\x80\xa9");
        if (width && split) {
            finish();
            value.remove_prefix(width);
        } else {
            line += value.front();
            value.remove_prefix(1);
        }
    }
    finish();
    return output;
}
}
