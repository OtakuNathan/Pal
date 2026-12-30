#pragma once
#include "transport.hpp"
#include <charconv>
namespace tg {
// Decode exactly one layer of StatusCard::row quoting. Never reinterpret
// decoded endpoint names as markup or as new escapes.
inline std::string status_value(std::string_view s) {
    std::string value;
    while (!s.empty()) {
        if (s.starts_with("&#")) {
            unsigned code{};
            auto end = s.data() + s.size();
            auto r = std::from_chars(s.data() + 2, end, code);
            if (r.ec == std::errc{} && r.ptr != end && *r.ptr == ';' && code < 128 &&
                std::string_view("\\[]<>&$").find(static_cast<char>(code)) != s.npos) {
                value += static_cast<char>(code);
                s.remove_prefix(r.ptr + 1 - s.data());
                continue;
            }
        }
        if (s.size() > 1 && s.front() == '\\' &&
            std::string_view("`*_~#+-.!|=").find(s[1]) != s.npos)
            s.remove_prefix(1);
        value += s.front();
        s.remove_prefix(1);
    }
    return value;
}
struct StatusText {
    std::string body;
    Json entities = Json::array();
    size_t units{};
    void append(std::string_view value) {
        body += value;
        for (unsigned char c : value)
            if ((c & 0xc0) != 0x80)
                units += c >= 0xf0 ? 2 : 1;
    }
    void bold(std::string_view value) {
        auto start = units;
        append(value);
        if (units > start)
            entities.push_back({{"type", "bold"}, {"offset", start}, {"length", units - start}});
    }
    // Only decode the known control templates. Free text, tool output and
    // proposal fields can contain arbitrary Markdown and must stay literal.
    static StatusText control(std::string_view input) {
        if (input.starts_with("**🤖 Pal status**"))
            return render(input);
        constexpr std::string_view prefixes[] = {"# Model\n",
                                                 "# Thinking level\n",
                                                 "# Model switch\n",
                                                 "# Pal Control Panel\n",
                                                 "# Cache policy\n",
                                                 "**Model switched**\n",
                                                 "**Thinking level updated**\n",
                                                 "**Debug log:** ",
                                                 "**LLM endpoints refreshed.**"};
        bool known = false;
        for (auto prefix : prefixes)
            if (input.starts_with(prefix))
                known = true;
        if (!known)
            return {};
        StatusText out;
        while (!input.empty()) {
            auto line = input.substr(0, input.find('\n'));
            input.remove_prefix(line.size());
            if (line.starts_with("# "))
                out.bold(line.substr(2));
            else {
                if (line.starts_with("> **"))
                    line.remove_prefix(2);
                if (line.starts_with("- ")) {
                    out.append("• ");
                    line.remove_prefix(2);
                }
                size_t first = 0;
                for (size_t i = 0; i < line.size();) {
                    if (line[i] == '\\' && i + 1 < line.size()) {
                        i += 2;
                        continue;
                    }
                    auto rest = line.substr(i);
                    auto marker =
                        rest.starts_with("**") ? std::string_view("**") : std::string_view("`");
                    if (!rest.starts_with(marker)) {
                        ++i;
                        continue;
                    }
                    size_t end = i + marker.size();
                    while (end < line.size() && !line.substr(end).starts_with(marker))
                        end += line[end] == '\\' && end + 1 < line.size() ? 2 : 1;
                    if (end == line.size())
                        return {};
                    out.append(status_value(line.substr(first, i - first)));
                    auto start = out.units;
                    out.append(
                        status_value(line.substr(i + marker.size(), end - i - marker.size())));
                    if (out.units > start)
                        out.entities.push_back({{"type", marker == "**" ? "bold" : "code"},
                                                {"offset", start},
                                                {"length", out.units - start}});
                    first = i = end + marker.size();
                }
                out.append(status_value(line.substr(first)));
            }
            if (!input.empty()) {
                out.append("\n");
                input.remove_prefix(1);
            }
        }
        return out;
    }
    // Match only the resident status document, never arbitrary Markdown.
    static StatusText render(std::string_view input) {
        StatusText out;
        if (!input.starts_with("**🤖 Pal status**\n\n> **State**: "))
            return out;
        while (!input.empty()) {
            auto end = input.find("\n\n");
            auto title = input.substr(0, end);
            if (end == input.npos || title.size() < 5 || !title.starts_with("**") ||
                !title.ends_with("**"))
                return {};
            input.remove_prefix(end + 2);
            if (!out.body.empty())
                out.append("\n\n");
            out.bold(title.substr(2, title.size() - 4));
            out.append("\n\n");
            auto quote = out.entities.size();
            auto start = out.units;
            out.entities.push_back({{"type", "blockquote"}, {"offset", start}});
            auto rows = input.substr(0, input.find("\n\n"));
            if (rows.empty())
                return {};
            input.remove_prefix(rows.size());
            if (!input.empty())
                input.remove_prefix(2);
            while (!rows.empty()) {
                auto line = rows.substr(0, rows.find('\n'));
                rows.remove_prefix(line.size());
                if (!line.starts_with("> **"))
                    return {};
                line.remove_prefix(4);
                constexpr std::string_view another = " · **";
                for (;;) {
                    auto split = line.find("**: ");
                    if (split == line.npos)
                        return {};
                    out.bold(status_value(line.substr(0, split)));
                    out.append(": ");
                    line.remove_prefix(split + 4);
                    auto next = line.find(another);
                    out.append(status_value(line.substr(0, next)));
                    if (next == line.npos)
                        break;
                    out.append(" · ");
                    line.remove_prefix(next + another.size());
                }
                if (!rows.empty()) {
                    rows.remove_prefix(1);
                    out.append("\n");
                }
            }
            out.entities[quote]["length"] = out.units - start;
        }
        return out;
    }
};
}
