#pragma once
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "dreaming_plan.hpp"
#include <cmath>

namespace pal::native_v1::dreaming::request {
using plan::Json;
inline Receipt bad() {
    return {Status::invalid, "invalid Dreaming model profile"};
}
inline Receipt policy(Json input) noexcept {
    auto* levels = &input["levels"];
    if (!levels->is_array() || !input["output"].is_number_unsigned() || input["output"] == 0 ||
        !(input["limit"].is_null() || input["limit"].is_number_unsigned()))
        return {Status::invalid, "invalid dreaming endpoint policy"};
    for (auto value = (*levels).cbegin(); value != (*levels).cend(); ++value)
        if (!value->is_string())
            return {Status::invalid, "invalid reasoning level"};
    Json thinking = nullptr;
    for (auto level : {"low", "off", "minimal", "medium", "high", "xhigh", "max"})
        if (std::find(levels->begin(), levels->end(), level) != levels->end()) {
            wire_json::replace(&thinking, level);
            break;
        }
    auto output = input["output"].get<uint64_t>();
    if (!input["limit"].is_null() && input["limit"] != 0)
        output = std::min(output, input["limit"].get<uint64_t>());
    return {Status::ok, Json{{"thinking", thinking}, {"output", output}}.dump()};
}

// Compile all three immutable request heads once per captured endpoint pair.
// The canonical config and endpoint fragments preserve the original spelling of
// numbers, including provider capabilities larger than uint64_t.
inline Receipt profile(Json input) noexcept {
    auto* prompts = &input["prompts"];
    auto* schemas = &input["schemas"];
    if (!prompts->is_array() || prompts->size() != 4 || !schemas->is_array() ||
        schemas->size() != 2 || !input["config"].is_string() || !input["models"].is_string() ||
        !input["session"].is_string() || !input["routes"].is_object())
        return bad();
    for (auto p = (*prompts).cbegin(); p != (*prompts).cend(); ++p)
        if (!plan::id(&*p))
            return bad();
    Json normalized = Json::array();
    for (auto schema = (*schemas).cbegin(); schema != (*schemas).cend(); ++schema) {
        if (!plan::id(&*schema))
            return bad();
        auto value = Json::parse(schema->get<std::string>(), nullptr, false);
        if (!value.is_object())
            return bad();
        normalized.push_back(transfer::move(value));
    }
    auto raw = input["config"].get<std::string>(), models = input["models"].get<std::string>();
    auto config = Json::parse(raw, nullptr, false);
    if (!config.is_object() || !Json::accept(models) ||
        !config["request_timeout_seconds"].is_number() || config["request_timeout_seconds"] <= 0)
        return bad();
    Json endpoints, thinking, policies;
    for (auto name : {"merge", "review"}) {
        auto route = std::exchange(input["routes"][name], {});
        if (!route.is_object() || !route["id"].is_string())
            return bad();
        wire_json::put(&endpoints, name, route["id"]);
        wire_json::put(&route, "output", config["output_tokens"]);
        auto limits = policy(transfer::move(route));
        if (limits.status != Status::ok)
            return limits;
        auto item = Json::parse(limits.text, nullptr, false);
        if (!item.is_object())
            return bad();
        wire_json::put(&thinking, name, item["thinking"]);
        wire_json::put(&item, "timeout", config["request_timeout_seconds"]);
        wire_json::put(&policies, name, transfer::move(item));
    }
    auto key =
        plan::sha256("{\"algorithm_version\":\"merge_tree_v3\",\"config\":" + raw +
                     ",\"endpoints\":" + endpoints.dump() + ",\"models\":" + models +
                     ",\"prompts\":" + prompts->dump() + ",\"schemas\":" + normalized.dump() +
                     ",\"thinking\":" + thinking.dump() + "}");
    if (key.empty())
        return plan::digest_failure();
    auto session = input["session"].get<std::string>();
    Json heads = Json::array();
    for (auto name : {"fact", "case", "review"}) {
        bool review = std::string_view(name) == "review";
        auto purpose = review ? "review" : "merge";
        auto text =
            review ? (*prompts)[3].get<std::string>()
                   : (*prompts)[0].get<std::string>() +
                         (*prompts)[std::string_view(name) == "fact" ? 1 : 2].get<std::string>();
        text += "\nOutput schema:\n" + (*schemas)[review ? 1 : 0].get<std::string>();
        heads.push_back({{"kind", name},
                         {"route", purpose},
                         {"purpose", std::string("memory_dreaming_") + purpose},
                         {"system", transfer::move(text)},
                         {"policy", policies[purpose]}});
    }
    return {Status::ok,
            Json{{"heads", transfer::move(heads)},
                 {"endpoints", endpoints},
                 {"fingerprint", key},
                 {"scope", "memory:dreaming:" + (session.empty() ? key : session)},
                 {"correction", "\nPrevious output was invalid. Correct this structural error: "}}
                .dump()};
}

inline Receipt completion(Json input) noexcept {
    auto usage = std::exchange(input["usage"], {});
    auto* delta = &input["delta"];
    if (!usage.is_object() || !delta->is_object() || !input["finish"].is_string())
        return bad();
    for (auto key : {"calls", "input_tokens", "output_tokens"}) {
        if (!usage[key].is_number_unsigned() ||
            (std::string_view(key) != "calls" && !(*delta)[key].is_number_unsigned()))
            return bad();
        auto count = usage[key].get<uint64_t>(), increment = std::string_view(key) == "calls"
                                                                 ? uint64_t{1}
                                                                 : (*delta)[key].get<uint64_t>();
        if (increment > std::numeric_limits<uint64_t>::max() - count)
            return {Status::invalid, "Dreaming usage overflow"};
        wire_json::put(&usage, key, count + increment);
    }
    if (!usage["cost"].is_number() || !(*delta)["cost"].is_number())
        return bad();
    auto cost = usage["cost"].get<double>() + (*delta)["cost"].get<double>();
    if (!std::isfinite(cost))
        return {Status::invalid, "Dreaming cost overflow"};
    wire_json::put(&usage, "cost", cost);
    auto finish = input["finish"].get<std::string>();
    auto outcome = finish == "stop" || finish == "end_turn" ? "complete"
                   : finish == "length"                     ? "capacity"
                                                            : "failed";
    return {Status::ok, Json{{"usage", transfer::move(usage)}, {"outcome", outcome}}.dump()};
}
}
