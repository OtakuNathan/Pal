#pragma once
#include "builtin_cache_lifetime.hpp"
#include "pal_native/model_binding_policy.hpp"
#include <charconv>
#include <cmath>
#include <limits>
#include <array>

namespace pal::native_v1::model::assembly {
namespace binding {
using J = ir::Json;
inline std::string string_field(J const& value, std::string_view key, std::string fallback = {}) {
    auto found = value.find(std::string(key));
    return found != value.end() && found->is_string() ? found->get<std::string>()
                                                      : std::move(fallback);
}
inline bool truth(J const& value) {
    if (value.is_null())
        return false;
    if (value.is_boolean())
        return value.get<bool>();
    if (value.is_number())
        return value.get<double>() != 0;
    return !value.empty() && (!value.is_string() || !value.get_ref<std::string const&>().empty());
}
inline bool truth_field(J const& value, std::string_view key) {
    auto found = value.find(std::string(key));
    return found != value.end() && truth(*found);
}
inline bool false_field(J const& value, std::string_view key) {
    auto found = value.find(std::string(key));
    return found != value.end() && found->is_boolean() && !found->get<bool>();
}
inline bool explicit_openai(std::string_view d) {
    return d == "openai_responses_explicit" || d == "openai_chat_explicit" ||
           d == "openrouter_openai_explicit";
}
inline bool explicit_anthropic(std::string_view d) {
    return d == "anthropic_explicit" || d == "openrouter_anthropic_explicit";
}
inline bool automatic(std::string_view d) {
    return d == "openai_automatic" || d == "openrouter_automatic" ||
           d == "openrouter_anthropic_automatic";
}
inline bool explicit_gpt(std::string model) {
    model = lower(std::move(model));
    if (model.starts_with("openai/"))
        model.erase(0, 7);
    for (std::string_view prefix : {"gpt-5.6", "gpt-6-astra"}) {
        if (model == prefix)
            return true;
        if (model.starts_with(prefix) && model.size() > prefix.size() + 1 &&
            model[prefix.size()] == '-' &&
            std::all_of(model.begin() + prefix.size() + 1, model.end(), [](char c) {
                return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-';
            }))
            return true;
    }
    return model == "gpt-6-sol" || model == "gpt-6-luna" || model == "gpt-6.1-sol" ||
           model == "gpt-6.1-terra" || model == "gpt-6.2-astra" || model == "gpt-6.2-sol";
}
inline std::string host(std::string_view url) {
    auto scheme = url.find("://");
    if (scheme == url.npos)
        return {};
    auto start = scheme + 3, end = url.find_first_of("/?#", start);
    auto authority = url.substr(start, end == url.npos ? url.size() - start : end - start);
    if (auto at = authority.rfind('@'); at != authority.npos)
        authority.remove_prefix(at + 1);
    if (auto port = authority.find(':'); port != authority.npos)
        authority = authority.substr(0, port);
    return lower(std::string(authority));
}
inline std::optional<double> number(J const& value) {
    if (value.is_boolean())
        return value.get<bool>() ? 1. : 0.;
    if (value.is_number())
        return value.get<double>();
    if (value.is_string()) {
        auto text = trim(value.get<std::string>());
        if (text.starts_with("+"))
            text.erase(0, 1);
        double value = 0;
        auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
        if (parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size())
            return value;
    }
    return {};
}
inline double real(J const& value, std::string_view key, double fallback) {
    auto found = value.find(std::string(key));
    if (found == value.end() || found->is_null())
        return fallback;
    auto n = number(*found);
    return n ? std::max(0., *n) : fallback;
}
inline std::optional<std::uint64_t> integer(J const& value, std::string_view key,
                                            std::uint64_t fallback) {
    auto found = value.find(std::string(key));
    if (found == value.end() || found->is_null())
        return fallback;
    if (found->is_number_unsigned())
        return found->get<std::uint64_t>();
    if (found->is_number_integer())
        return std::max<std::int64_t>(0, found->get<std::int64_t>());
    if (found->is_string()) {
        auto text = trim(found->get<std::string>());
        if (text.starts_with("+"))
            text.erase(0, 1);
        if (text.starts_with("-"))
            return 0;
        std::uint64_t out = 0;
        auto parsed = std::from_chars(text.data(), text.data() + text.size(), out);
        if (parsed.ec == std::errc::result_out_of_range)
            return {};
        return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() ? out : fallback;
    }
    auto n = number(*found);
    if (!n)
        return fallback;
    if (!std::isfinite(*n) || *n >= 18446744073709551616.)
        return {};
    return *n <= 0 ? 0 : static_cast<std::uint64_t>(*n);
}
inline bool parameter(J const& capabilities, std::string name) {
    auto explicit_value = capabilities.find("supports_" + name);
    if (explicit_value != capabilities.end() && explicit_value->is_boolean())
        return explicit_value->get<bool>();
    auto unsupported = capabilities.find("unsupported_request_parameters");
    if (unsupported == capabilities.end())
        return true;
    if (unsupported->is_string())
        return lower(trim(unsupported->get<std::string>())) != name;
    if (unsupported->is_array())
        for (auto const& item : *unsupported)
            if (item.is_string() && lower(trim(item.get<std::string>())) == name)
                return false;
    return true;
}
inline bool model_in(std::string_view model, std::initializer_list<std::string_view> values) {
    return std::find(values.begin(), values.end(), model) != values.end();
}
inline bool name_suffix(std::string_view value) {
    return !value.empty() && std::all_of(value.begin(), value.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '.' || c == '-';
    });
}
inline bool dated_model(std::string_view model, std::string_view base) {
    if (model == base)
        return true;
    return model.starts_with(base) && model.size() == base.size() + 9 &&
           model[base.size()] == '-' &&
           std::all_of(model.begin() + base.size() + 1, model.end(),
                       [](char c) { return c >= '0' && c <= '9'; });
}
inline bool standard_gpt(std::string_view model) {
    return model_in(model, {"gpt-6-astra", "gpt-6-luna", "gpt-6-sol", "gpt-6.1-sol",
                            "gpt-6.1-terra", "gpt-6.2-astra", "gpt-6.2-sol"});
}
inline std::optional<BindingRoutePolicy> route_policy(BindingPolicyQuery query) {
    BindingRoutePolicy result;
    auto url = query.url;
    while (!url.empty() && url.back() == '/')
        url.pop_back();
    auto counter_url = url;
    bool key = query.auth == "api_key_ref" && !truth_field(query.capabilities, "access_profile");
    if (query.transport == "websocket") {
        if (model_in(url, {"https://api.openai.com/v1", "https://api.openai.com/v1/responses",
                           "wss://api.openai.com/v1", "wss://api.openai.com/v1/responses"}))
            counter_url = "https://api.openai.com/v1";
        else
            key = false;
    }
    auto model = std::string_view(query.model);
    bool responses = query.shape == "openai_response",
         messages = query.shape == "anthropic_messages",
         gemini = query.shape == "gemini_interactions";
    bool openai_model =
        (model.starts_with("gpt-") && name_suffix(model.substr(4))) ||
        (model.size() >= 2 && model[0] == 'o' && model[1] >= '1' && model[1] <= '9' &&
         (model.size() == 2 || (model[2] == '-' && name_suffix(model.substr(3)))));
    if (key && responses && counter_url == "https://api.openai.com/v1" && openai_model)
        result.counter = query.shape;
    if (key && messages &&
        model_in(counter_url, {"https://api.anthropic.com", "https://api.anthropic.com/v1"}) &&
        model.starts_with("claude-"))
        result.counter = query.shape;
    if (key && gemini && counter_url == "https://generativelanguage.googleapis.com/v1beta" &&
        model.starts_with("gemini-") && name_suffix(model.substr(7)))
        result.counter = query.shape;
    bool direct = result.counter == "openai_response" && standard_gpt(model);
    bool gateway = url == "https://openrouter.ai/api/v1" && model.starts_with("openai/") &&
                   standard_gpt(model.substr(7));
    bool native_compact = key && responses && query.transport == "http" &&
                          url == "https://api.openai.com/v1" && standard_gpt(model);
    auto strategy = string_field(query.capabilities, "compaction_strategy", "auto");
    if (query.capabilities.contains("compaction_strategy") &&
        !query.capabilities.at("compaction_strategy").is_string())
        return {};
    if (strategy == "auto")
        strategy = native_compact ? "openai_responses" : "semantic_checkpoint";
    if (strategy != "semantic_checkpoint" && !(strategy == "openai_responses" && native_compact))
        return {};
    result.compact = std::move(strategy);
    if (gateway ||
        (result.counter == "openai_response" && model_in(model, {"gpt-6.2-sol", "gpt-6.2-astra"})))
        result.max_input = 922000;
    if (!truth_field(query.capabilities, "allow_long_context_pricing")) {
        if (gateway || direct)
            result.standard_input = 272000;
        else if (result.counter == "anthropic_messages" && dated_model(model, "claude-haiku-5-5"))
            result.standard_input = 100000;
        else if (result.counter == "gemini_interactions" && model == "gemini-3.1-pro-preview")
            result.standard_input = 200000;
    }
    auto configured = integer(query.capabilities, "physical_context_window", 0);
    if (!configured)
        return {};
    std::uint64_t known = 0;
    if (direct || gateway)
        known = 1050000;
    else if (result.counter == "anthropic_messages" &&
             (dated_model(model, "claude-haiku-5-5") || dated_model(model, "claude-sonnet-5-5") ||
              dated_model(model, "claude-opus-5-5") || dated_model(model, "claude-fable-5-2")))
        known = 1000000;
    else if (result.counter == "gemini_interactions" &&
             model_in(model, {"gemini-3.1-pro-preview", "gemini-4-neon", "gemini-4-hydrogen",
                              "gemini-4-carbon"}))
        known = 1048576;
    result.physical_window = known ? (*configured ? std::min(*configured, known) : known)
                                   : (*configured ? *configured : query.context_window);
    return result;
}
inline J shape_options(BindingPolicyQuery query) {
    auto& caps = query.capabilities;
    auto shape = query.shape, model = query.model, url = query.url;
    while (!url.empty() && url.back() == '/')
        url.pop_back();
    bool responses = shape == "openai_response", completion = shape == "openai_completion",
         messages = shape == "anthropic_messages", gemini = shape == "gemini_interactions";
    auto instruction = string_field(caps, "request_instruction_mode", "auto");
    auto out = J::object();
    out["instructions"] = (responses || completion || messages)
                              ? instruction != "chronological"
                              : gemini && (instruction == "auto" || instruction == "interaction");
    out["send_temperature"] = parameter(caps, "temperature");
    if (responses) {
        auto canonical = model.starts_with("openai/") ? model.substr(7) : model;
        out["reasoning_context"] = parameter(caps, "reasoning.context");
        out["send_store"] = parameter(caps, "store");
        out["send_include"] = parameter(caps, "include");
        out["instructions_are_suffix"] =
            (canonical == "gpt-6.2-astra" || canonical == "gpt-6.2-sol") &&
            (url == "https://api.openai.com/v1" || url == "https://openrouter.ai/api/v1");
        out["effort_updates"] =
            !truth_field(caps, "access_profile") &&
            ((url == "https://api.openai.com/v1" &&
              model_in(canonical, {"gpt-6-astra", "gpt-6-sol", "gpt-6-luna", "gpt-6.1-sol",
                                   "gpt-6.1-terra", "gpt-6.2-astra", "gpt-6.2-sol"})) ||
             (url == "https://openrouter.ai/api/v1" && model == "openai/gpt-6.2-sol"));
    }
    if (messages) {
        auto canonical = claude(model);
        bool scoped =
            model_in(canonical,
                     {"claude-fable-5-2", "claude-fable-5-1", "claude-fable-5", "claude-mythos-5-2",
                      "claude-mythos-5-1", "claude-mythos-5", "claude-opus-5-5", "claude-opus-5",
                      "claude-opus-4-8", "claude-sonnet-5-5", "claude-haiku-5-5"});
        out["turn_scoped_instructions"] =
            scoped && (instruction == "auto" || instruction == "turn_scoped") &&
            (url == "https://api.anthropic.com" ||
             (url == "https://openrouter.ai/api" && model.starts_with("anthropic/") &&
              instruction == "turn_scoped"));
        out["effort_updates"] =
            !truth_field(caps, "access_profile") &&
            ((url == "https://api.anthropic.com" &&
              model_in(canonical, {"claude-fable-5-2", "claude-fable-5-1", "claude-mythos-5-2",
                                   "claude-mythos-5-1", "claude-opus-5-5", "claude-opus-5",
                                   "claude-sonnet-5-5", "claude-haiku-5-5"})) ||
             (url == "https://openrouter.ai/api" && model.starts_with("anthropic/") &&
              canonical == "claude-opus-5-5"));
    }
    // Model vocabulary and chronological transitions are independent of the
    // shape. Only reviewed model identities constrain the configured enum.
    // Unknown models retain their explicit endpoint declaration and never
    // acquire chronological support by shape alone.
    auto five = J::array({"low", "medium", "high", "xhigh", "max"});
    auto with_off = five;
    with_off.insert(with_off.begin(), "off");
    auto openai = model.starts_with("openai/") ? model.substr(7) : model;
    auto anthropic = claude(model);
    J allowed = nullptr;
    if (responses &&
        model_in(openai, {"gpt-6.2-astra", "gpt-6.2-sol", "gpt-6-astra", "gpt-6.1-sol"}))
        allowed = five;
    if (responses && model_in(openai, {"gpt-6-sol", "gpt-6-luna", "gpt-6.1-terra"}))
        allowed = with_off;
    if (messages && model_in(anthropic, {"claude-fable-5-2", "claude-fable-5-1",
                                         "claude-mythos-5-2", "claude-mythos-5-1"}))
        allowed = five;
    if (messages && model_in(anthropic, {"claude-opus-5-5", "claude-opus-5", "claude-sonnet-5-5",
                                         "claude-haiku-5-5"}))
        allowed = with_off;
    if (gemini && model_in(model, {"gemini-4-carbon", "gemini-4-argon"}))
        allowed = J::array({"low", "medium", "high"});
    if (gemini && model_in(model, {"gemini-4-hydrogen", "gemini-4-neon"}))
        allowed = J::array({"low", "medium", "high", "xhigh"});
    if ((completion || messages) &&
        model_in(model, {"glm-5.4", "glm-5.3", "glm-5.3-flash", "glm-5.3-flashx"}))
        allowed = J::array({"low", "high", "max"});
    if ((completion || messages || responses) &&
        model_in(model, {"deepseek-flash", "deepseek-v4-pro", "deepseek-v4.1-pro"}))
        allowed = J::array({"off", "minimal", "low", "medium", "high", "xhigh", "max"});
    if (!allowed.is_null())
        out["effort_allowed_levels"] = allowed;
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
        for (auto const& level : non_off)
            effort_append_from[level.get<std::string>()] = non_off;
    }
    out["effort_append_from"] = std::move(effort_append_from);
    if (messages || gemini)
        out["temperature_with_reasoning"] =
            caps.contains("supports_temperature") && caps.at("supports_temperature") == true;
    if (gemini)
        out["store"] = string_field(caps, "continuation_mode") != "full";
    auto sampling = string_field(caps, "sampling_policy");
    if ((responses || completion) &&
        (!caps.contains("sampling_policy") || caps.at("sampling_policy").is_null())) {
        auto canonical = model.starts_with("openai/") ? model.substr(7) : model;
        if (model_in(canonical, {"gpt-6.2-astra", "gpt-6.2-sol", "gpt-6-astra", "gpt-6.1-sol"}))
            sampling = "unsupported";
        else if (model_in(canonical, {"gpt-6.1-terra", "gpt-6-sol", "gpt-6-luna"}))
            sampling = "requires_no_reasoning";
    }
    if (!sampling.empty())
        out["sampling_policy"] = sampling == "supported" ? "standard" : sampling;
    return out;
}
// Built-in policy vocabulary belongs to the selected image. An extension
// image may implement a different explicit contract instead of extending
// the resident or the Python compatibility router.
inline std::optional<std::string> strict_endpoint_issue(BindingPolicyQuery const& query,
                                                        bool subscription_image,
                                                        bool continuation_image) {
    bool responses = query.shape == "openai_response",
         completion = query.shape == "openai_completion",
         messages = query.shape == "anthropic_messages",
         gemini = query.shape == "gemini_interactions";
    if (!responses && !completion && !messages && !gemini)
        return "unsupported native endpoint shape";
    // These are explicit cold declarations, not optional hints. Do not turn
    // a malformed value into a default strategy through string_field.
    auto declared_enum = [&query](std::string_view key,
                                  std::initializer_list<std::string_view> values,
                                  bool nullable = false) {
        auto item = query.capabilities.find(key);
        if (item == query.capabilities.end() || (nullable && item->is_null()))
            return true;
        if (!item->is_string())
            return false;
        return std::ranges::find(values, item->get_ref<std::string const&>()) != values.end();
    };
    if (!declared_enum("continuation_mode", {"auto", "full"}))
        return "invalid native continuation mode";
    if (!declared_enum("request_instruction_mode",
                       {"auto", "chronological", "turn_scoped", "interaction"}) ||
        (string_field(query.capabilities, "request_instruction_mode") == "interaction" && !gemini))
        return "invalid native request instruction mode";
    if (!declared_enum("sampling_policy", {"supported", "unsupported", "requires_no_reasoning"},
                       true) ||
        (!(responses || completion) && query.capabilities.contains("sampling_policy") &&
         !query.capabilities.at("sampling_policy").is_null()))
        return "invalid sampling policy";
    if (!declared_enum("reasoning_context", {"auto", "current_turn", "all_turns"}, true) ||
        (!responses && query.capabilities.contains("reasoning_context") &&
         !query.capabilities.at("reasoning_context").is_null()))
        return "invalid native reasoning context";
    auto url = std::string_view(query.url);
    while (url.ends_with('/'))
        url.remove_suffix(1);
    auto account = std::string_view(query.credential_ref);
    constexpr std::string_view prefix = "pal.chatgpt:";
    bool subscription =
        subscription_image && responses && query.auth == "oauth" &&
        query.transport == "websocket" && url == "https://api.openai.com/v1" &&
        string_field(query.capabilities, "access_profile") == "openai_chatgpt" &&
        account.starts_with(prefix) && account.size() > prefix.size() &&
        trim(std::string(account.substr(prefix.size()))) == account.substr(prefix.size());
    auto continuation_mode = string_field(query.capabilities, "continuation_mode");
    bool continuation = continuation_mode != "full" && (gemini || query.transport == "websocket");
    if (!subscription && (query.transport != "http" || query.auth != "api_key_ref" ||
                          (continuation && !continuation_image)))
        return "native endpoint access or continuation policy refused";
    if (query.credential_ref.empty())
        return "native endpoint has no credential reference";
    constexpr std::string_view local[] = {"replay_endpoint_aliases",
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
    for (auto it = query.capabilities.begin(); it != query.capabilities.end(); ++it) {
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
inline std::optional<BindingColdPolicy> cold_plan(BindingPolicyQuery const& query,
                                                  BindingPolicy const& policy,
                                                  bool subscription_image, bool continuation_image,
                                                  bool deepseek_image) {
    if (!query.cold || !query.strict_endpoint || query.cold->replay_origin.empty())
        return {};
    auto const& request = *query.cold;
    auto const& caps = query.capabilities;
    bool responses = query.shape == "openai_response",
         messages = query.shape == "anthropic_messages",
         gemini = query.shape == "gemini_interactions";
    if ((subscription_image && (query.auth != "oauth" || !responses)) ||
        (continuation_image && (!gemini || string_field(caps, "continuation_mode") == "full")) ||
        (deepseek_image && !messages))
        return {};
    BindingColdPolicy out;
    out.base_url = query.url;
    out.access_profile = string_field(caps, "access_profile");
    auto& options = out.mount_options;
    options = policy.wire_options;
    options.erase("effort_allowed_levels");
    options.erase("effort_append_from");
    if (query.auth == "api_key_ref") {
        // Existing access strategy consumes references only. The actual
        // secret store and request scope remain separate runtime authority.
        auto ref = query.credential_ref;
        auto sep = ref.find(':');
        auto service = sep == ref.npos ? ref : trim(ref.substr(0, sep));
        auto account = sep == ref.npos ? std::string("api-key") : trim(ref.substr(sep + 1));
        if (service.empty()) {
            service = ref;
            account = "api-key";
        }
        if (account.empty())
            account = "api-key";
        auto header = messages ? "x-api-key" : gemini ? "x-goog-api-key" : "Authorization";
        auto prefix = messages || gemini ? "" : "Bearer ";
        if (ref.empty())
            return {};
        options["api_key_access"] = {{"environment", ref},
                                     {"service", std::move(service)},
                                     {"account", std::move(account)},
                                     {"header", header},
                                     {"prefix", prefix}};
    } else if (subscription_image) {
        constexpr std::string_view prefix = "pal.chatgpt:";
        if (!query.credential_ref.starts_with(prefix))
            return {};
        while (out.base_url.ends_with('/'))
            out.base_url.pop_back();
        options["access_account"] = query.credential_ref.substr(prefix.size());
        options["generation_transport"] = "websocket";
        options["continuation_mode"] = string_field(caps, "continuation_mode", "auto");
    } else
        return {};
    options["vision"] = request.vision;
    if (!gemini)
        options["cache_affinity"] = {{"kind", policy.affinity},
                                     {"profile", policy.affinity_profile}};
    auto cache = caps.value("prompt_cache", J::object());
    if (cache.is_null())
        cache = J::object();
    auto paid = [&](std::string ttl) {
        if (!request.secrets_available)
            return false;
        return builtin_cache_lifetime({query.provider,
                                       query.model,
                                       query.shape,
                                       query.url,
                                       query.auth,
                                       query.transport,
                                       {std::move(ttl)},
                                       {},
                                       string_field(cache, "protocol") == "general"})
            .paid.has_value();
    };
    if (policy.economic) {
        out.cache_turn_plan = true;
        auto const& e = *policy.economic;
        options["anthropic_cache_policy"] = {
            {"gateway", e.gateway}, {"minimum", e.minimum},     {"threshold", e.threshold},
            {"read", e.read},       {"anchor_write", e.anchor}, {"frontier_write", e.frontier}};
        options["anthropic_cache_binding"] = e.generation;
        if (paid("1h")) {
            options["anthropic_keepalive"] = true;
            out.paid_carrier_capture = true;
        }
    }
    if (policy.marker) {
        auto const& marker = *policy.marker;
        options["cache_marker_policy"] = {
            {"mode", policy.mode}, {"gateway", marker.gateway}, {"lookup_limit", marker.limit}};
        if (policy.mode == "explicit" && responses && paid("30m")) {
            options["response_keepalive"] = true;
            out.paid_carrier_capture = true;
            out.cache_turn_plan = true;
        }
        if (policy.mode == "explicit" && !marker.gateway &&
            policy.route.compact == "openai_responses")
            options["compact_cache_marker_policy"] = {{"lookup_limit", marker.limit},
                                                      {"profile", policy.affinity_profile},
                                                      {"empty_scope", "pal:resident"}};
    }
    if (subscription_image && (policy.marker || !policy.route.counter.empty() ||
                               policy.route.compact != "semantic_checkpoint"))
        return {};
    if (options.contains("effort_updates")) {
        options["native_origin"] = request.replay_origin;
        options["thinking_levels"] = request.levels;
    }
    if (!policy.route.counter.empty())
        options["count_input"] = true;
    if (policy.route.compact == "openai_responses")
        options["compact"] = true;
    if (auto image = caps.find("native_model"); image != caps.end() && !image->is_null()) {
        if (!image->is_object())
            return {};
        if (auto features = image->find("features"); features != image->end()) {
            if (!features->is_array())
                return {};
            for (auto const& feature : *features) {
                if (!feature.is_string())
                    return {};
                if ((feature == "unsigned_reasoning" || feature == "private_recovery_replay") &&
                    deepseek_image)
                    continue;
                if (feature == "subscription_access" && subscription_image)
                    continue;
                if (feature == "response_continuation" &&
                    (continuation_image || subscription_image))
                    continue;
                return {};
            }
        }
        if (auto assembly = image->find("options"); assembly != image->end()) {
            if (!assembly->is_object())
                return {};
            if (!assembly->empty())
                options["assembly_options"] = *assembly;
        }
    }
    auto instructions = truth_field(policy.wire_options, "instructions");
    auto scoped = messages && truth_field(policy.wire_options, "turn_scoped_instructions");
    auto effort = truth_field(policy.wire_options, "effort_updates");
    out.instructions = {instructions, responses && instructions,
                        responses && instructions &&
                            truth_field(policy.wire_options, "instructions_are_suffix"),
                        scoped, gemini && instructions};
    out.history = {request.vision, scoped,         effort && (messages || responses),
                   deepseek_image, deepseek_image, instructions,
                   messages,       responses};
    if (auto context = caps.find("reasoning_context");
        context != caps.end() && !context->is_null()) {
        if (!responses || !context->is_string())
            return {};
        if (*context == "auto")
            out.reasoning_context = ir::ReasoningContext::automatic;
        else if (*context == "current_turn")
            out.reasoning_context = ir::ReasoningContext::current_turn;
        else if (*context == "all_turns")
            out.reasoning_context = ir::ReasoningContext::all_turns;
        else
            return {};
    }
    // A reviewed cross-model replay relation is declared by the image,
    // not inferred from model name prefixes by the resident.
    auto url = query.url;
    while (url.ends_with('/'))
        url.pop_back();
    if (responses && query.auth == "api_key_ref" && !query.credential_ref.empty() &&
        out.access_profile.empty() && url == "https://api.openai.com/v1" &&
        model_in(query.model, {"gpt-5.6-sol", "gpt-5.6-terra", "gpt-5.6-luna"}))
        out.replay_family = "openai-responses-5.6";
    auto recovery = J::object();
    if (auto raw = caps.find("max_output_recovery"); raw != caps.end()) {
        if (raw->is_object())
            recovery = *raw;
        else if (raw->is_boolean())
            out.recovery_enabled = raw->get<bool>();
        else if (!raw->is_null())
            return {};
    }
    if (auto enabled = recovery.find("enabled"); enabled != recovery.end())
        out.recovery_enabled = truth(*enabled);
    // The nested declaration is the effective value even when explicitly
    // null or malformed; the historical fallback for an invalid attempt
    // count is the configured default, never the overridden outer count.
    auto recovery_upper = recovery.contains("upper_limit")
                              ? integer(recovery, "upper_limit", 0)
                              : integer(caps, "max_output_tokens_upper_limit", 0);
    auto recovery_attempts =
        recovery.contains("max_continuations")
            ? integer(recovery, "max_continuations", request.default_recovery_attempts)
            : integer(caps, "max_output_recovery_attempts", request.default_recovery_attempts);
    if (!recovery_upper || !recovery_attempts)
        return {};
    out.recovery_upper = *recovery_upper;
    out.recovery_attempts = *recovery_attempts;
    return out;
}
inline BindingPolicy compile(BindingPolicyQuery query, bool subscription_image = false,
                             bool continuation_image = false, bool deepseek_image = false) {
    BindingPolicy result;
    auto refuse = [](std::string why) {
        BindingPolicy value;
        value.diagnostic = std::move(why);
        return value;
    };
    if (!query.capabilities.is_object())
        return refuse("invalid native endpoint capabilities");
    if (query.strict_endpoint)
        if (auto error = strict_endpoint_issue(query, subscription_image, continuation_image))
            return refuse(std::move(*error));
    if (query.capabilities.contains("sampling_policy") &&
        !query.capabilities.at("sampling_policy").is_null() &&
        !query.capabilities.at("sampling_policy").is_string())
        return refuse("invalid sampling policy");
    auto options = query.capabilities.value("prompt_cache", J::object());
    if (options.is_null())
        options = J::object();
    if (!options.is_object())
        return refuse("prompt_cache must be an object");
    if (auto ttl = options.find("reminder_ttl_seconds");
        ttl != options.end() && !ttl->is_null() &&
        (!ttl->is_number_integer() ||
         (!ttl->is_number_unsigned() && ttl->get<std::int64_t>() <= 0) || *ttl == 0))
        return refuse("reminder_ttl_seconds must be a positive integer");
    std::string explicit_d = "none", implicit_d = "none";
    auto shape = query.shape, provider = lower(trim(query.provider));
    bool responses = shape == "openai_response", completion = shape == "openai_completion",
         messages = shape == "anthropic_messages", gemini = shape == "gemini_interactions";
    auto configured = string_field(options, "protocol");
    if (options.contains("protocol") && !options.at("protocol").is_null()) {
        if (configured == "general" || configured == "none") {
        } else if (configured == "openai_responses_explicit" && responses) {
            explicit_d = configured;
            implicit_d = "openai_automatic";
        } else if (configured == "openai_chat_explicit" && completion) {
            explicit_d = configured;
            implicit_d = "openai_automatic";
        } else if (configured == "openrouter_openai_explicit" && (responses || completion)) {
            explicit_d = configured;
            implicit_d = "openrouter_automatic";
        } else if (configured == "openrouter_anthropic_explicit" && messages) {
            explicit_d = configured;
            implicit_d = "openrouter_automatic";
        } else if (configured == "anthropic_explicit" && messages) {
            explicit_d = configured;
        } else if (configured == "openrouter_anthropic_automatic" && messages)
            implicit_d = configured;
        else if ((configured == "openai_automatic" || configured == "openrouter_automatic") &&
                 (responses || completion))
            implicit_d = configured;
        else
            return refuse("cache protocol does not support endpoint shape");
    } else if (!gemini) {
        bool gateway = provider == "openrouter" || host(query.url) == "openrouter.ai";
        bool openai = provider == "openai" || provider == "chatgpt";
        if (gateway)
            implicit_d = "openrouter_automatic";
        else if (openai)
            implicit_d = "openai_automatic";
        if (messages && (gateway || provider == "anthropic"))
            explicit_d = gateway ? "openrouter_anthropic_explicit" : "anthropic_explicit";
        else if ((responses || completion) && (gateway || openai) && explicit_gpt(query.model))
            explicit_d = gateway     ? "openrouter_openai_explicit"
                         : responses ? "openai_responses_explicit"
                                     : "openai_chat_explicit";
    }
    std::string mode = "implicit", profile = trim(string_field(options, "cache_profile")), legacy;
    if (false_field(options, "enabled"))
        mode = "disabled";
    else if (options.contains("mode"))
        mode = string_field(options, "mode");
    else if (!profile.empty()) {
        if (!explicit_openai(explicit_d))
            return refuse("cache_profile requires supported OpenAI cache endpoint");
        std::string profile_d;
        if (profile == "openai_explicit_economic_v1") {
            mode = "explicit";
            profile_d = "openai_responses_explicit";
            legacy = "openai_session_chase_tail_v2";
        } else if (profile == "openrouter_astra_legacy_explicit") {
            mode = "explicit";
            profile_d = "openrouter_openai_explicit";
            legacy = "openai_session_chase_tail_v2";
        } else if (profile == "openrouter_astra_provider_implicit") {
            mode = "implicit";
            profile_d = "openrouter_automatic";
            legacy = "provider_implicit";
        } else if (profile == "openrouter_astra_hybrid_anchor") {
            mode = "hybrid";
            profile_d = "openrouter_automatic";
            legacy = "fixed_anchors";
        } else
            return refuse("unknown cache_profile");
        auto dialect = string_field(options, "dialect");
        if (!dialect.empty() && dialect != profile_d && dialect != explicit_d)
            return refuse("cache_profile conflicts with explicit dialect");
        result.profile_id = profile;
    } else if (truth_field(options, "dialect")) {
        auto dialect = string_field(options, "dialect");
        if (dialect == "none")
            mode = "disabled";
        else if (explicit_openai(dialect) || explicit_anthropic(dialect)) {
            if (explicit_d != dialect)
                return refuse("cache dialect does not match endpoint protocol");
            mode = "explicit";
        } else if (automatic(dialect))
            mode = "implicit";
        else
            return refuse("unknown cache dialect");
    }
    if (mode == "hybrid" && !explicit_openai(explicit_d))
        return refuse("cache mode unavailable");
    if (mode == "explicit" && !explicit_openai(explicit_d) && !explicit_anthropic(explicit_d))
        return refuse("cache mode unavailable");
    if (mode != "disabled" && mode != "implicit" && mode != "hybrid" && mode != "explicit")
        return refuse("cache mode unavailable");
    if (options.contains("mode") && mode == "disabled" && !false_field(options, "enabled"))
        return refuse("cache mode unavailable");
    auto dialect = mode == "disabled" ? "none" : mode == "implicit" ? implicit_d : explicit_d;
    result.mode = mode;
    result.dialect = dialect;
    auto raw_profile = string_field(options, "cache_profile");
    if (truth_field(options, "cache_profile") && !options.at("cache_profile").is_string())
        return refuse("invalid cache profile identity");
    result.affinity = "none";
    result.affinity_profile = raw_profile;
    if (mode == "disabled" ||
        (mode == "implicit" && (dialect == "none" || dialect == "openrouter_anthropic_automatic")))
        result.affinity_profile.clear();
    else if (mode == "implicit") {
        if (dialect == "openai_automatic")
            result.affinity = "key";
        else if (dialect == "openrouter_automatic")
            result.affinity = result.profile_id.empty() ? "session" : "key_session";
        else
            return refuse("unsupported automatic cache policy");
    } else if (explicit_openai(dialect) && (responses || completion)) {
        bool gateway = dialect == "openrouter_openai_explicit";
        auto url = query.url;
        while (!url.empty() && url.back() == '/')
            url.pop_back();
        auto limit =
            responses &&
                    (url == "https://api.openai.com/v1" || url == "https://openrouter.ai/api/v1") &&
                    !truth_field(query.capabilities, "access_profile")
                ? 52u
                : 4u;
        result.marker = BindingMarker{gateway, mode == "hybrid" ? 2u : limit};
        result.affinity = gateway ? "key_session" : "key";
    } else if (mode == "explicit" && messages && explicit_anthropic(dialect)) {
        bool gateway = dialect == "openrouter_anthropic_explicit";
        auto minimum = integer(options, "minimum_tokens", query.minimum),
             threshold = integer(options, "net_threshold_tokens", query.threshold);
        auto read = real(options, "read_multiplier", .1),
             anchor = real(options, "anchor_write_multiplier", 2.),
             frontier = real(options, "frontier_write_multiplier",
                             real(options, "write_multiplier", 1.25));
        if (!minimum || !threshold || !std::isfinite(read) || !std::isfinite(anchor) ||
            !std::isfinite(frontier))
            return refuse("unrepresentable native Anthropic economics");
        auto generation = string_field(options, "generation", "0");
        result.economic = BindingEconomics{gateway,
                                           *minimum,
                                           *threshold,
                                           read,
                                           anchor,
                                           frontier,
                                           generation.empty() ? "0" : generation};
        result.affinity = gateway ? "session" : "none";
    } else
        return refuse("unsupported explicit cache policy");
    result.strategy = mode == "explicit" && !result.economic ? "openai_session_chase_tail_v2"
                      : mode == "hybrid"                     ? "fixed_anchors"
                                                             : legacy;
    auto route = route_policy(query);
    if (!route)
        return refuse("invalid native compact route policy");
    result.route = std::move(*route);
    if (query.strict_endpoint || query.cold) {
        result.wire_options = shape_options(query);
        // Reuse the flags produced by this exact shape/model policy; the
        // admission rule must not carry a second list of supported models.
        if (query.strict_endpoint &&
            string_field(query.capabilities, "request_instruction_mode") == "turn_scoped" &&
            !truth_field(result.wire_options, "turn_scoped_instructions"))
            return refuse("native turn-scoped instruction mode unsupported");
        if (query.cold) {
            result.cold =
                cold_plan(query, result, subscription_image, continuation_image, deepseek_image);
            if (!result.cold)
                return refuse("native cold mount strategy refused");
        }
    } else
        result.wire_options = shape_options(std::move(query));
    result.valid = true;
    return result;
}
}
}
