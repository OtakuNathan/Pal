#pragma once
#include "../persistence/legacy_display.hpp"
#include <algorithm>
namespace pal::native_v1::memory::revision_text {
namespace display = persistence::legacy_display;
inline std::optional<std::string> lexical(std::string raw) {
    auto doc = display::parse(raw);
    if (!doc || doc->kind != display::Kind::object)
        return {};
    std::string text;
    for (auto key : {"title", "summary", "search_text", "rendered"}) {
        auto it = std::ranges::find(doc->keys, key);
        if (it == doc->keys.end())
            continue;
        auto const* node = &(doc->children[static_cast<std::size_t>(it - doc->keys.begin())]);
        if (node->kind == display::Kind::constant && node->text == "None")
            continue;
        if (node->kind != display::Kind::string)
            return {};
        if (!text.empty())
            text += '\n';
        text += node->text;
    }
    return text;
}
}
