#pragma once
#include "poll_owner.hpp"
#include "transport.hpp"
#include <deque>
#include <map>
#include <optional>

namespace tg {
// Display traffic never joins the final-reply queue. Only public Checklist
// facts are recognized. In particular run_shell and arbitrary JSON stay silent.
struct Display {
    struct Status {
        Json address;
        Clock::time_point next{};
    };
    struct Preview {
        Json address;
        std::string body;
    };
    Request request;
    std::map<std::string, Status> typing;
    std::map<std::string, Clock::time_point> last;
    std::map<std::string, Preview> changes;
    std::map<std::string, uint64_t> pinned;
    std::deque<Json> pins, markers;
    std::string current, method;
    Json address;

    void observe(Json row, const auto& routes, const std::string& endpoint) {

        auto topic = text(row, "topic");
        auto& e = row["event"];
        if (!e.is_object())
            return;
        auto start = [&](const Json& turn) {
            auto id = text(turn, "turn_id");
            if (id.empty() || text(turn, "endpoint_id") != endpoint ||
                !turn.contains("reply_target"))
                return;
            for (auto& [_, route] : routes) {
                if (turn["reply_target"] == parse(route.snapshot)) {
                    typing.try_emplace(id, Status{route.address});
                    return;
                }
            }
        };
        if (topic == "runtime.snapshot" && e["turns"].is_array()) {
            typing.clear();
            for (auto& turn : e["turns"])
                start(turn);
        } else if (topic == "turn.start")
            start(e);
        else if (topic == "turn.end")
            typing.erase(text(e, "turn_id"));
    }
    void echo(Json row, const auto& routes) {
        if (!row.is_object() || row["tag"] != "checklist" || row["ok"] != true)
            return;
        auto name = text(row, "tool_name");
        if (name != "upsert_checklist" && name != "close_checklist" &&
            name != "complete_checklist_step")
            return;
        auto token = number(row["route_token"]);
        auto route = std::find_if(routes.begin(), routes.end(),
                                  [&](const auto& item) { return item.second.token == token; });
        if (route == routes.end())
            return;
        auto target = route->second.address;
        auto key = target.dump();
        auto& data = row["payload"];
        if (!data.is_object() || (!changes.contains(key) && changes.size() >= 32))
            return;
        if (data["action"] == "clear" && data["active"] == false) {
            changes[key] = {target, {}};
            return;
        }
        if (data["active"] != true || !data["steps"].is_array() ||
            !data["first"].is_number_unsigned() || !data["done"].is_number_unsigned())
            return;
        auto done = number(data["done"]), total = number(data["total"]),
             first = number(data["first"]);
        if (first >= total || done >= total || total > 64 ||
            data["steps"].size() != std::min<uint64_t>(8, total - first))
            return;
        auto body = "Checklist progress " + std::to_string(done) + "/" + std::to_string(total);
        if (first)
            body += "\n… " + std::to_string(first) + " earlier steps";
        for (auto& item : data["steps"]) {
            auto step = text(item, "step");
            if (step.empty() || step.size() > 640)
                return;
            body += text(item, "status") == "completed" ? "\n✅ " : "\n⬜ ";
            body += step;
        }
        auto left = total - first - data["steps"].size();
        if (left)
            body += "\n… " + std::to_string(left) + " more steps";
        changes[key] = {target, std::move(body)};
    }
    bool pump(Http& io, const std::string& url) {
        if (request.active())
            return true;
        if (!markers.empty()) {
            method = "setMessageReaction";
            auto next = std::move(markers.front());
            markers.pop_front();
            if (!request.start(io, url + method, std::move(next), 3))
                std::fprintf(stderr, "telegram receipt marker unavailable\n");
            return true;
        }
        if (!pins.empty()) {
            method = "pinChatMessage";
            auto item = std::move(pins.front());
            pins.pop_front();
            return request.start(io, url + method, std::move(item), 3);
        }
        while (!changes.empty()) {
            auto node = changes.extract(changes.begin());
            current = node.key();
            address = node.mapped().address;
            auto payload = address;
            auto& body = node.mapped().body;
            auto previous = pinned.find(current);
            if (previous == pinned.end() && (body.empty() || pinned.size() >= 64))
                continue;
            if (previous != pinned.end()) {
                payload.erase("message_thread_id");
                payload["message_id"] = previous->second;
                method = body.empty() ? "deleteMessage" : "editMessageText";
            } else {
                method = "sendMessage";
            }
            if (!body.empty())
                payload["text"] = body;
            return request.start(io, url + method, std::move(payload), 4);
        }
        auto now = Clock::now();
        std::erase_if(last,
                      [&](auto& entry) { return now - entry.second > std::chrono::seconds(5); });
        for (auto& [_, status] : typing) {
            if (status.next > now)
                continue;
            auto key = status.address.dump();
            if (last.contains(key) && now - last.at(key) < std::chrono::seconds(2))
                continue;
            auto payload = status.address;
            payload["action"] = "typing";
            last[key] = now;
            status.next = now + std::chrono::seconds(4);
            method = "sendChatAction";
            return request.start(io, url + method, std::move(payload), 3);
        }
        return true;
    }
    void finish(CURLcode code) {
        auto row = request.result(code);
        if (!row.is_object() || row["ok"] != true) {
            std::fprintf(stderr, "telegram display %s unconfirmed\n", method.c_str());
            return;
        }
        if (method == "deleteMessage")
            pinned.erase(current);
        if (method == "sendMessage" && row["result"].is_object()) {
            auto message = number(row["result"]["message_id"]);
            if (!message)
                return;
            pinned[current] = message;
            pins.push_back({{"chat_id", address["chat_id"]},
                            {"message_id", message},
                            {"disable_notification", true}});
        }
    }
};
} // namespace tg
