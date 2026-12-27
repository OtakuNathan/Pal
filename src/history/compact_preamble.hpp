#pragma once
#include "pal_native/prompt_ir.hpp"
#include "pal_native/utf8_whitespace.hpp"

namespace pal::native_v1::history::compact_preamble {
// Pal previously appended a dated line to developer instructions. Python's
// reference rule accepts Unicode decimal digits and preserves a final newline.
template <class Decimal>
std::optional<std::pair<std::size_t, std::size_t>> retired_date(std::string_view text,
                                                                Decimal decimal) {
    constexpr std::string_view label = "UTC context date: ";
    auto end = text.size() - std::size_t(text.ends_with('\n'));
    auto tail = text.substr(0, end);
    constexpr auto maximum = label.size() + 8 * 4 + 2;
    auto start = end > maximum ? end - maximum : 0;
    auto offset = tail.substr(start).rfind(label);
    if (offset == text.npos)
        return {};
    auto mark = start + offset;
    if (mark && !tail.substr(0, mark).ends_with("\n\n"))
        return {};
    auto pos = mark + label.size();
    for (unsigned i = 0; i < 10; ++i) {
        if (pos == end)
            return {};
        auto cp = utf8::consume_scalar(tail, &pos);
        if (i == 4 || i == 7) {
            if (cp != '-')
                return {};
        } else if (!decimal(cp))
            return {};
    }
    if (pos != end)
        return {};
    auto first = mark ? mark - 2 : 0;
    return std::pair{first, end - first};
}

// Inputs are the shape's validated logical preambles. Select only complete
// equivalent successors; a substantive edit keeps the original coverage.
template <class Decimal>
bool covers_successor(ir::Json const* source, ir::Json const* successor, Decimal decimal) {
    if (source == successor || *source == *successor)
        return true;
    std::size_t next = 0;
    for (auto item = (*source).cbegin(); item != (*source).cend(); ++item) {
        auto content = item->find("content");
        if (item->value("role", std::string_view{}) == "developer" && content != item->end() &&
            content->is_array() && content->size() == 1) {
            auto const* block = &content->front();
            auto value = block->find("text");
            if (block->is_object() && block->value("type", std::string_view{}) == "input_text" &&
                value != block->end() && value->is_string()) {
                auto const* text = &value->get_ref<std::string const&>();
                if (auto cut = retired_date(*text, decimal)) {
                    if (cut->second == text->size())
                        continue;
                    if (next == successor->size())
                        return false;
                    auto normalized = *item;
                    normalized["content"][0]["text"].get_ref<std::string&>().erase(cut->first,
                                                                                   cut->second);
                    if (normalized != (*successor)[next++])
                        return false;
                    continue;
                }
            }
        }
        if (next == successor->size() || *item != (*successor)[next++])
            return false;
    }
    return next == successor->size();
}
}
