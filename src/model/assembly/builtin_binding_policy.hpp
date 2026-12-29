#pragma once
#include "../../include/pal_native/json_write.hpp"
#include "../../include/pal_native/transfer.hpp"
#include "../strategy/builtin_plan.hpp"
namespace pal::native_v1::model::assembly {
namespace binding {
inline J shape_options(BindingPolicyQuery query) {
    auto* caps = &query.capabilities;
    auto shape = query.shape;
    auto const* facts = strategy_options(caps);
    bool responses = shape == "openai_response", completion = shape == "openai_completion",
         messages = shape == "anthropic_messages", gemini = shape == "gemini_interactions";
    auto instruction = string_field(caps, "request_instruction_mode", "auto");
    auto out = J::object();
    wire_json::put(&out, "instructions",
                   (responses || completion || messages)
                       ? instruction != "chronological"
                       : gemini && (instruction == "auto" || instruction == "interaction"));
    wire_json::put(&out, "send_temperature", parameter(caps, "temperature"));
    if (responses) {
        wire_json::put(&out, "reasoning_context", parameter(caps, "reasoning.context"));
        wire_json::put(&out, "send_store", parameter(caps, "store"));
        wire_json::put(&out, "send_include", parameter(caps, "include"));
        wire_json::put(&out, "instructions_are_suffix",
                       truth_field(facts, "instructions_are_suffix"));
    }
    if (messages)
        wire_json::put(
            &out, "turn_scoped_instructions",
            instruction == "turn_scoped" ||
                (instruction == "auto" && truth_field(facts, "turn_scoped_instructions")));
    if (messages || responses)
        wire_json::put(&out, "effort_updates", truth_field(facts, "effort_updates"));
    J allowed = facts->value("effort_allowed_levels", J(nullptr));
    if (!allowed.is_null())
        wire_json::put(&out, "effort_allowed_levels", allowed);
    // History applies this desired->allowed-root relation, but does not decide
    // which mode transitions or model levels can be encoded.
    J effort_append_from = J::object();
    if (out.contains("effort_updates") && out["effort_updates"] == true) {
        auto non_off = allowed.is_null()
                           ? J::array({"minimal", "low", "medium", "high", "xhigh", "max"})
                           : allowed;
        for (auto it = non_off.begin(); it != non_off.end(); ++it)
            if (*it == "off") {
                non_off.erase(it);
                break;
            }
        for (auto level = non_off.cbegin(); level != non_off.cend(); ++level)
            wire_json::put(&effort_append_from, level->get<std::string>(), non_off);
    }
    wire_json::put(&out, "effort_append_from", transfer::move(effort_append_from));
    if (messages || gemini)
        wire_json::put(&out, "temperature_with_reasoning",
                       caps->contains("supports_temperature") &&
                           caps->at("supports_temperature") == true);
    if (gemini)
        wire_json::put(&out, "store", string_field(caps, "continuation_mode") != "full");
    auto sampling = string_field(caps, "sampling_policy");
    if (!sampling.empty())
        wire_json::put(&out, "sampling_policy", sampling == "supported" ? "standard" : sampling);
    return out;
}
// Built-in policy vocabulary belongs to the selected image. An extension
// image may implement a different explicit contract instead of extending
// the resident or the Python compatibility router.
inline std::optional<std::string> strict_endpoint_issue(BindingPolicyQuery const* query,
                                                        bool subscription_image,
                                                        bool continuation_image) {
    bool responses = query->shape == "openai_response",
         completion = query->shape == "openai_completion",
         messages = query->shape == "anthropic_messages",
         gemini = query->shape == "gemini_interactions";
    if (!responses && !completion && !messages && !gemini)
        return "unsupported native endpoint shape";
    // These are explicit cold declarations, not optional hints. Do not turn
    // a malformed value into a default strategy through string_field.
    auto declared_enum = [query](std::string_view key,
                                 std::initializer_list<std::string_view> values, bool nullable) {
        auto item = query->capabilities.find(key);
        if (item == query->capabilities.end() || (nullable && item->is_null()))
            return true;
        if (!item->is_string())
            return false;
        return std::ranges::find(values, item->get_ref<std::string const&>()) != values.end();
    };
    if (!declared_enum("continuation_mode", {"auto", "full"}, false))
        return "invalid native continuation mode";
    if (!declared_enum("request_instruction_mode",
                       {"auto", "chronological", "turn_scoped", "interaction"}, false) ||
        (string_field(&query->capabilities, "request_instruction_mode") == "interaction" &&
         !gemini))
        return "invalid native request instruction mode";
    if (!declared_enum("sampling_policy", {"supported", "unsupported", "requires_no_reasoning"},
                       true) ||
        (!(responses || completion) && query->capabilities.contains("sampling_policy") &&
         !query->capabilities.at("sampling_policy").is_null()))
        return "invalid sampling policy";
    if (!declared_enum("reasoning_context", {"auto", "current_turn", "all_turns"}, true) ||
        (!responses && query->capabilities.contains("reasoning_context") &&
         !query->capabilities.at("reasoning_context").is_null()))
        return "invalid native reasoning context";
    auto url = std::string_view(query->url);
    while (url.ends_with('/'))
        url.remove_suffix(1);
    auto account = std::string_view(query->credential_ref);
    constexpr std::string_view prefix = "pal.chatgpt:";
    bool subscription =
        subscription_image && responses && query->auth == "oauth" &&
        query->transport == "websocket" && url == "https://api.openai.com/v1" &&
        string_field(&query->capabilities, "access_profile") == "openai_chatgpt" &&
        account.starts_with(prefix) && account.size() > prefix.size() &&
        trim(std::string(account.substr(prefix.size()))) == account.substr(prefix.size());
    auto continuation_mode = string_field(&query->capabilities, "continuation_mode");
    bool continuation = continuation_mode != "full" && (gemini || query->transport == "websocket");
    if (!subscription && (query->transport != "http" || query->auth != "api_key_ref" ||
                          (continuation && !continuation_image)))
        return "native endpoint access or continuation policy refused";
    if (query->credential_ref.empty())
        return "native endpoint has no credential reference";
    constexpr std::string_view local[] = {"replay_endpoint_aliases",
                                          "strategy_options",
                                          "max_output_recovery",
                                          "max_output_recovery_attempts",
                                          "max_output_tokens_upper_limit",
                                          "prompt_cache",
                                          "allow_long_context_pricing",
                                          "physical_context_window",
                                          "request_instruction_mode",
                                          "compaction_strategy",
                                          "continuation_mode",
                                          "native_model"};
    constexpr std::string_view common[] = {"sampling_policy", "supports_temperature",
                                           "unsupported_request_parameters"};
    constexpr std::string_view response[] = {"supports_store", "supports_include",
                                             "supports_reasoning.context", "reasoning_context"};
    for (auto it = query->capabilities.begin(); it != query->capabilities.end(); ++it) {
        auto key = std::string_view(it.key());
        if (std::find(std::begin(local), std::end(local), key) != std::end(local) ||
            std::find(std::begin(common), std::end(common), key) != std::end(common))
            continue;
        if (responses &&
            std::find(std::begin(response), std::end(response), key) != std::end(response))
            continue;
        if (subscription && key == "access_profile")
            continue;
        // A declared null reasoning context has no wire effect.
        if (key == "reasoning_context" && it->is_null())
            continue;
        return "unsupported native endpoint capability";
    }
    return {};
}
inline std::optional<BindingColdPolicy> cold_plan(BindingPolicyQuery const* query,
                                                  BindingPolicy const* policy,
                                                  bool subscription_image, bool continuation_image,
                                                  bool deepseek_image) {
    if (!query->cold || !query->strict_endpoint || query->cold->replay_origin.empty())
        return {};
    auto const* request = &*query->cold;
    auto const* caps = &query->capabilities;
    bool responses = query->shape == "openai_response",
         messages = query->shape == "anthropic_messages",
         gemini = query->shape == "gemini_interactions";
    if ((subscription_image && (query->auth != "oauth" || !responses)) ||
        (continuation_image && (!gemini || string_field(caps, "continuation_mode") == "full")) ||
        (deepseek_image && !messages))
        return {};
    auto instructions = truth_field(&policy->wire_options, "instructions");
    auto scoped = messages && truth_field(&policy->wire_options, "turn_scoped_instructions");
    auto effort = truth_field(&policy->wire_options, "effort_updates");
    BindingColdPolicy out{
        .mount_options = policy->wire_options,
        .history = {request->vision, scoped, effort && (messages || responses), deepseek_image,
                    deepseek_image, instructions, messages, responses},
        .instructions = {instructions, responses && instructions,
                         responses && instructions &&
                             truth_field(&policy->wire_options, "instructions_are_suffix"),
                         scoped, gemini && instructions}};
    out.base_url.assign(query->url);
    out.access_profile.assign(string_field(caps, "access_profile"));
    auto* options = &out.mount_options;
    if (messages && truth_field(strategy_options(caps), "always_adaptive"))
        wire_json::put(options, "always_adaptive", true);
    options->erase("effort_allowed_levels");
    options->erase("effort_append_from");
    if (query->auth == "api_key_ref") {
        // Existing access strategy consumes references only. The actual
        // secret store and request scope remain separate runtime authority.
        auto ref = query->credential_ref;
        auto sep = ref.find(':');
        auto service = sep == ref.npos ? ref : trim(ref.substr(0, sep));
        auto account = sep == ref.npos ? std::string("api-key") : trim(ref.substr(sep + 1));
        if (service.empty()) {
            service.assign(ref);
            account.assign("api-key");
        }
        if (account.empty())
            account.assign("api-key");
        auto header = messages ? "x-api-key" : gemini ? "x-goog-api-key" : "Authorization";
        auto prefix = messages || gemini ? "" : "Bearer ";
        if (ref.empty())
            return {};
        wire_json::put(options, "api_key_access",
                       {{"environment", ref},
                        {"service", transfer::move(service)},
                        {"account", transfer::move(account)},
                        {"header", header},
                        {"prefix", prefix}});
    } else if (subscription_image) {
        constexpr std::string_view prefix = "pal.chatgpt:";
        if (!query->credential_ref.starts_with(prefix))
            return {};
        while (out.base_url.ends_with('/'))
            out.base_url.pop_back();
        wire_json::put(options, "access_account", query->credential_ref.substr(prefix.size()));
        wire_json::put(options, "generation_transport", "websocket");
        wire_json::put(options, "continuation_mode",
                       string_field(caps, "continuation_mode", "auto"));
    } else
        return {};
    wire_json::put(options, "vision", request->vision);
    if (!gemini)
        wire_json::put(options, "cache_affinity",
                       {{"kind", policy->affinity}, {"profile", policy->affinity_profile}});
    auto cache = caps->value("prompt_cache", J::object());
    if (cache.is_null())
        wire_json::replace(&cache, J::object());
    auto terms = declared_paid_terms(&cache);
    if (!terms)
        return {};
    auto paid = [request, query, cache_protocol = string_field(&cache, "protocol") == "general",
                 prices = &*terms](std::string ttl) {
        if (!request->secrets_available)
            return false;
        return builtin_cache_lifetime({query->provider,
                                       query->model,
                                       query->shape,
                                       query->url,
                                       query->auth,
                                       query->transport,
                                       {transfer::move(ttl)},
                                       {},
                                       cache_protocol,
                                       *prices})
            .paid.has_value();
    };
    if (policy->economic) {
        out.cache_turn_plan = true;
        auto const* e = &*policy->economic;
        wire_json::put(options, "anthropic_cache_policy",
                       {{"gateway", e->gateway},
                        {"minimum", e->minimum},
                        {"threshold", e->threshold},
                        {"read", e->read},
                        {"anchor_write", e->anchor},
                        {"frontier_write", e->frontier}});
        wire_json::put(options, "anthropic_cache_binding", e->generation);
        if (paid("1h")) {
            wire_json::put(options, "anthropic_keepalive", true);
            out.paid_carrier_capture = true;
        }
    }
    if (policy->marker) {
        auto const* marker = &*policy->marker;
        wire_json::put(options, "cache_marker_policy",
                       {{"mode", policy->mode},
                        {"gateway", marker->gateway},
                        {"lookup_limit", marker->limit}});
        if (policy->mode == "explicit" && responses && paid("30m")) {
            wire_json::put(options, "response_keepalive", true);
            out.paid_carrier_capture = true;
            out.cache_turn_plan = true;
        }
        if (policy->mode == "explicit" && !marker->gateway &&
            policy->route.compact == "openai_responses")
            wire_json::put(options, "compact_cache_marker_policy",
                           {{"lookup_limit", marker->limit},
                            {"profile", policy->affinity_profile},
                            {"empty_scope", "pal:resident"}});
    }
    if (subscription_image && (policy->marker || !policy->route.counter.empty() ||
                               policy->route.compact != "semantic_checkpoint"))
        return {};
    if (options->contains("effort_updates")) {
        wire_json::put(options, "native_origin", request->replay_origin);
        wire_json::put(options, "thinking_levels", request->levels);
    }
    if (!policy->route.counter.empty())
        wire_json::put(options, "count_input", true);
    if (policy->route.compact != "semantic_checkpoint")
        wire_json::put(options, "compact", true);
    if (auto image = caps->find("native_model"); image != caps->end() && !image->is_null()) {
        if (!image->is_object())
            return {};
        if (auto features = image->find("features"); features != image->end()) {
            if (!features->is_array())
                return {};
            for (auto feature = (*features).cbegin(); feature != (*features).cend(); ++feature) {
                if (!feature->is_string())
                    return {};
                if ((*feature == "unsigned_reasoning" || *feature == "private_recovery_replay") &&
                    deepseek_image)
                    continue;
                if (*feature == "subscription_access" && subscription_image)
                    continue;
                if (*feature == "response_continuation" &&
                    (continuation_image || subscription_image))
                    continue;
                return {};
            }
        }
        if (auto assembly = image->find("options"); assembly != image->end()) {
            if (!assembly->is_object())
                return {};
            if (!assembly->empty())
                wire_json::put(options, "assembly_options", *assembly);
        }
    }
    if (auto context = caps->find("reasoning_context");
        context != caps->end() && !context->is_null()) {
        if (!responses || !context->is_string())
            return {};
        if (*context == "auto")
            out.reasoning_context.emplace(ir::ReasoningContext::automatic);
        else if (*context == "current_turn")
            out.reasoning_context.emplace(ir::ReasoningContext::current_turn);
        else if (*context == "all_turns")
            out.reasoning_context.emplace(ir::ReasoningContext::all_turns);
        else
            return {};
    }
    // Compatibility requires an explicit declaration on both endpoints.
    // The replay catalogue independently checks credential, URL, shape and contract.
    out.replay_family.assign(string_field(strategy_options(caps), "replay_family"));
    auto recovery = J::object();
    if (auto raw = caps->find("max_output_recovery"); raw != caps->end()) {
        if (raw->is_object())
            wire_json::replace(&recovery, *raw);
        else if (raw->is_boolean())
            out.recovery_enabled = raw->get<bool>();
        else if (!raw->is_null())
            return {};
    }
    if (auto enabled = recovery.find("enabled"); enabled != recovery.end())
        out.recovery_enabled = truth(&*enabled);
    // The nested declaration is the effective value even when explicitly
    // null or malformed; the historical fallback for an invalid attempt
    // count is the configured default, never the overridden outer count.
    auto recovery_upper = recovery.contains("upper_limit")
                              ? integer(&recovery, "upper_limit", 0)
                              : integer(caps, "max_output_tokens_upper_limit", 0);
    auto recovery_attempts =
        recovery.contains("max_continuations")
            ? integer(&recovery, "max_continuations", request->default_recovery_attempts)
            : integer(caps, "max_output_recovery_attempts", request->default_recovery_attempts);
    if (!recovery_upper || !recovery_attempts)
        return {};
    out.recovery_upper = *recovery_upper;
    out.recovery_attempts = *recovery_attempts;
    return out;
}
inline BindingPolicy compile(BindingPolicyQuery query, bool subscription_image,
                             bool continuation_image, bool deepseek_image) {
    auto refuse = [](std::string why) {
        BindingPolicy value;
        value.diagnostic.assign(transfer::move(why));
        return value;
    };
    if (!query.capabilities.is_object())
        return refuse("invalid native endpoint capabilities");
    if (query.strict_endpoint)
        if (auto error = strict_endpoint_issue(&query, subscription_image, continuation_image))
            return refuse(*transfer::move(error));
    if (query.capabilities.contains("sampling_policy") &&
        !query.capabilities.at("sampling_policy").is_null() &&
        !query.capabilities.at("sampling_policy").is_string())
        return refuse("invalid sampling policy");
    // Standalone assembly probes have no endpoint selection. Both catalogue
    // paths supply the selected strategy's owned plan before calling us.
    BindingPolicy result{query.strategy_plan ? *std::exchange(query.strategy_plan, std::nullopt)
                                             : resolve(query)};
    if (!result.valid)
        return result;
    result.valid = false;
    if (query.strict_endpoint || query.cold) {
        wire_json::replace(&result.wire_options, shape_options(query));
        // Reuse the flags produced by this exact shape/model policy; the
        // admission rule must not carry a second list of supported models.
        if (query.strict_endpoint &&
            string_field(&query.capabilities, "request_instruction_mode") == "turn_scoped" &&
            !truth_field(&result.wire_options, "turn_scoped_instructions"))
            return refuse("native turn-scoped instruction mode unsupported");
        if (query.cold) {
            auto plan =
                cold_plan(&query, &result, subscription_image, continuation_image, deepseek_image);
            if (!plan)
                return refuse("native cold mount strategy refused");
            result.cold.emplace(*transfer::move(plan));
        }
    } else
        wire_json::replace(&result.wire_options, shape_options(transfer::move(query)));
    result.valid = true;
    return result;
}
inline BindingPolicy compile(BindingPolicyQuery query) {
    return compile(transfer::move(query), false, false, false);
}
}
}
