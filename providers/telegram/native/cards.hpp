#pragma once
#include "transport.hpp"
#include <array>
#include <map>
#include <openssl/rand.h>
#include <optional>
namespace tg {
inline constexpr std::string_view prompt_marker = "Pal • Reply to this card";
struct Card {
    std::string input;
    std::string scope, identity, tag, request, target;
    uint64_t message{};
    bool memory{};
    // Local edit handles never cross Portal. Only the original submit token does.
    std::map<std::string, std::string> edits;
    uint64_t prompt{};
    std::string selected;
    uint64_t recipient{};
    std::map<std::string, std::string> choices;
    static std::string handle() {
        std::array<unsigned char, 16> random{};
        if (RAND_bytes(random.data(), random.size()) != 1)
            return {};
        std::string data = "pal:";
        constexpr char digits[] = "0123456789abcdef";
        for (auto b : random) {
            data += digits[b >> 4];
            data += digits[b & 15];
        }
        return data;
    }
    bool buttons(Json& keyboard, Json rows) {
        if (!rows.is_array())
            return false;
        for (auto& row : rows) {
            if (!row.is_array() || row.empty() || row.size() > 8)
                return false;
            auto line = Json::array();
            for (auto& button : row) {
                auto title = text(button, "label"), token = text(button, "token");
                if (title.empty() || token.empty() || choices.size() + edits.size() >= 100)
                    return false;
                auto data = handle();
                if (data.empty())
                    return false;
                if (!choices.emplace(data, token).second)
                    return false;
                line.push_back({{"text", title}, {"callback_data", data}});
            }
            keyboard.push_back(std::move(line));
        }
        return true;
    }
    bool project(Json row, Json& payload) {
        auto kind = text(row, "interaction_kind");
        memory = kind == "memory_candidate_approval";
        identity = text(row, "interaction_id");
        auto body = text(row, "text");
        if (identity.empty() || body.empty() || !row["expires_at"].is_null() ||
            !row["items"].is_array() || !row["inputs"].is_array() || row["inputs"].size() > 1)
            return false;
        if (kind == "model_switch_confirmation")
            tag = "model_confirmation";
        else if (kind == "reset_confirmation" || kind == "model_menu" || kind == "control_panel")
            tag = kind;
        else if (kind == "memory_candidate_approval" || kind.starts_with("bunshin_"))
            tag = "interaction";
        else
            return false;
        auto keyboard = Json::array();
        if (!buttons(keyboard, row["buttons"]))
            return false;
        if (tag == "model_menu") {
            bool current = false;
            for (auto& line : keyboard) {
                if (line.size() != 1)
                    return false;
                auto label = text(line.front(), "text");
                if (label.starts_with("[active] ")) {
                    current = true;
                    line.front()["text"] = "> " + label.substr(9);
                }
            }
            if (current && body.starts_with("# Thinking level") && keyboard.size() > 1) {
                auto grouped = Json::array();
                for (size_t i = 0; i + 1 < keyboard.size(); ++i) {
                    if (i % 3 == 0)
                        grouped.push_back(Json::array());
                    grouped.back().push_back(std::move(keyboard[i].front()));
                }
                grouped.push_back(std::move(keyboard.back()));
                keyboard = std::move(grouped);
            }
        }
        for (auto& item : row["items"]) {
            if (!item.is_object() || !buttons(keyboard, item["buttons"]))
                return false;
            body += "\n\n" + text(item, "title") + " · " + text(item, "state") + "\n" +
                    text(item, "text");
        }
        if (!row["inputs"].empty()) {
            auto& field = row["inputs"].front();
            if (tag != "interaction" || !field.is_object() || field["input_id"] != "value" ||
                field["multiline"] != true)
                return false;
            input = text(field["submit"], "token");
            if (input.empty())
                return false;
            auto edit = [&](std::string label, std::string option) {
                auto data = handle();
                if (data.empty() || choices.contains(data) ||
                    choices.size() + edits.size() >= 100 ||
                    !edits.emplace(data, std::move(option)).second)
                    return Json{};
                return Json{{"text", std::move(label)}, {"callback_data", std::move(data)}};
            };
            if (kind == "bunshin_clarification") {
                auto pairs = Json::array();
                for (auto& line : keyboard)
                    for (auto& choice : line) {
                        auto button = edit("Edit", text(choice, "text"));
                        if (button.is_null())
                            return false;
                        pairs.push_back(Json::array({std::move(choice), std::move(button)}));
                    }
                keyboard = std::move(pairs);
            }
            auto custom = edit(kind == "bunshin_clarification" ? "Custom answer" : "Edit", {});
            if (custom.is_null())
                return false;
            keyboard.push_back(Json::array({std::move(custom)}));
            body = (memory ? "Edit field" : std::string(prompt_marker)) + " · " +
                   text(field, "label") + "\n" + body;
            auto value = text(field, "value");
            if (!value.empty())
                body += "\n\n" + value;
        }
        payload["text"] = body;
        if (!keyboard.empty())
            payload["reply_markup"] = {{"inline_keyboard", std::move(keyboard)}};
        return true;
    }
};
} // namespace tg
