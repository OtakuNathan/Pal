#pragma once
#include "pal_native/text_trim.hpp"
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pal::native_v1::control {
// Display-only values. No actions, callback payloads or model input are
// accepted by this projection. The caller supplies the committed catalogue.
struct PanelRow {
    std::string name, usage, description;
};
struct PanelRows {
    std::vector<PanelRow> rows;
};
struct MenuRow {
    std::string name, description;
};
struct PanelProjection {
    std::string text;
    std::vector<MenuRow> menu;
};

inline std::string markdown_literal(std::string value) {
    std::string result;
    result.reserve(value.size());
    for (auto ch : value) {
        if (std::string_view("`*_~#+-.!|=").find(ch) != std::string_view::npos) {
            result += '\\';
            result += ch;
        } else if (std::string_view("\\[]<>&$").find(ch) != std::string_view::npos) {
            result += "&#";
            result += std::to_string(static_cast<unsigned>(ch));
            result += ';';
        } else {
            result += ch;
        }
    }
    return result;
}
inline PanelProjection project_panel(PanelRows input) {
    PanelProjection result{"# Pal Control Panel\n\n**Commands**", {}};
    result.menu.reserve(input.rows.size());
    for (auto& row : input.rows) {
        auto usage = row.usage.empty() ? "/" + row.name : std::move(row.usage);
        auto description =
            row.description.empty() ? std::string("No description.") : row.description;
        result.text += "\n- **" + markdown_literal(std::move(usage)) + "** — " +
                       markdown_literal(std::move(description));
        auto name = text::strip(std::move(row.name));
        auto menu_description = text::strip(std::move(row.description));
        // Published command names are normalized ASCII by RouteRegistry.
        if (!name.empty() && !menu_description.empty())
            result.menu.push_back({std::move(name), std::move(menu_description)});
    }
    result.text = text::strip(std::move(result.text));
    return result;
}
}
