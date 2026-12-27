#pragma once
#include "status.hpp"

namespace tg {
// Approval text is evidence. Only turn complete fenced blocks into pre
// entities; never parse Markdown or unescape the command or standard input.
inline StatusText approval_text(std::string_view input) {
    StatusText out;
    while (!input.empty()) {
        auto end = input.find('\n');
        auto line = input.substr(0, end);
        auto ticks = line.find_first_not_of('`');
        auto fence = line.substr(0, ticks);
        auto language = line.substr(fence.size());
        if (end != input.npos && fence.size() >= 3 && (language.empty() || language == "sh")) {
            auto rest = input.substr(end + 1);
            auto close = rest.find(fence);
            auto after = close == rest.npos ? rest.npos : close + fence.size();
            if (close == rest.npos || !close || rest[close - 1] != '\n' ||
                (after < rest.size() && rest[after] != '\n') || out.entities.size() >= 100) {
                out.append(input);
                break;
            }
            auto start = out.units;
            out.append(rest.substr(0, close - 1));
            if (out.units > start) {
                Json entity = {{"type", "pre"}, {"offset", start}, {"length", out.units - start}};
                if (!language.empty())
                    entity["language"] = std::string(language);
                out.entities.push_back(std::move(entity));
            }
            input = rest.substr(after);
            continue;
        }
        if (end == input.npos) {
            out.append(input);
            break;
        }
        out.append(input.substr(0, end + 1));
        input.remove_prefix(end + 1);
    }
    return out;
}

inline void approval_entities(Json& payload, const Json& entities, size_t start, size_t units) {
    for (const auto& entity : entities) {
        auto offset = entity["offset"].get<size_t>();
        auto first = std::max(start, offset);
        auto last = std::min(start + units, offset + entity["length"].get<size_t>());
        if (first >= last)
            continue;
        auto part = entity;
        part["offset"] = first - start;
        part["length"] = last - first;
        payload["entities"].push_back(std::move(part));
    }
}
}
