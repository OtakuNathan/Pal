#pragma once
#include "../../include/pal_native/json_write.hpp"
#include "../../include/pal_native/transfer.hpp"
#include "../assembly/builtin_cache_lifetime.hpp"
#include "paid_terms.hpp"
#include "pal_native/model_binding_policy.hpp"
#include <charconv>
#include <cmath>
#include <limits>
#include <array>

namespace pal::native_v1::model::assembly {
namespace binding {
using J = ir::Json;
inline std::string string_field(J const* value, std::string_view key, std::string fallback) {
    auto found = value->find(std::string(key));
    return found != value->end() && found->is_string() ? found->get<std::string>()
                                                       : transfer::move(fallback);
}
inline std::string string_field(J const* value, std::string_view key) {
    return string_field(value, key, {});
}
inline bool truth(J const* value) {
    if (value->is_null())
        return false;
    if (value->is_boolean())
        return value->get<bool>();
    if (value->is_number())
        return value->get<double>() != 0;
    return !value->empty() &&
           (!value->is_string() || !value->get_ref<std::string const&>().empty());
}
inline bool truth_field(J const* value, std::string_view key) {
    auto found = value->find(std::string(key));
    return found != value->end() && truth(&*found);
}
inline bool false_field(J const* value, std::string_view key) {
    auto found = value->find(std::string(key));
    return found != value->end() && found->is_boolean() && !found->get<bool>();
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
inline std::string host(std::string_view url) {
    auto scheme = url.find("://");
    if (scheme == url.npos)
        return {};
    auto start = scheme + 3, end = url.find_first_of("/?#", start);
    auto authority = url.substr(start, end == url.npos ? url.size() - start : end - start);
    if (auto at = authority.rfind('@'); at != authority.npos)
        authority.remove_prefix(at + 1);
    if (auto port = authority.find(':'); port != authority.npos)
        authority.remove_suffix(authority.size() - port);
    return lower(std::string(authority));
}
inline std::optional<double> number(J const* value) {
    if (value->is_boolean())
        return value->get<bool>() ? 1. : 0.;
    if (value->is_number())
        return value->get<double>();
    if (value->is_string()) {
        auto text = trim(value->get<std::string>());
        if (text.starts_with("+"))
            text.erase(0, 1);
        double value = 0;
        auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
        if (parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size())
            return value;
    }
    return {};
}
inline double real(J const* value, std::string_view key, double fallback) {
    auto found = value->find(std::string(key));
    if (found == value->end() || found->is_null())
        return fallback;
    auto n = number(&*found);
    return n ? std::max(0., *n) : fallback;
}
inline std::optional<std::uint64_t> integer(J const* value, std::string_view key,
                                            std::uint64_t fallback) {
    auto found = value->find(std::string(key));
    if (found == value->end() || found->is_null())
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
    auto n = number(&*found);
    if (!n)
        return fallback;
    if (!std::isfinite(*n) || *n >= 18446744073709551616.)
        return {};
    return *n <= 0 ? 0 : static_cast<std::uint64_t>(*n);
}
inline bool parameter(J const* capabilities, std::string name) {
    auto explicit_value = capabilities->find("supports_" + name);
    if (explicit_value != capabilities->end() && explicit_value->is_boolean())
        return explicit_value->get<bool>();
    auto unsupported = capabilities->find("unsupported_request_parameters");
    if (unsupported == capabilities->end())
        return true;
    if (unsupported->is_string())
        return lower(trim(unsupported->get<std::string>())) != name;
    if (unsupported->is_array())
        for (auto item = (*unsupported).cbegin(); item != (*unsupported).cend(); ++item)
            if (item->is_string() && lower(trim(item->get<std::string>())) == name)
                return false;
    return true;
}
inline bool model_in(std::string_view model, std::initializer_list<std::string_view> values) {
    return std::find(values.begin(), values.end(), model) != values.end();
}
inline J const* strategy_options(J const* caps) {
    static const J empty = J::object();
    auto it = caps->find("strategy_options");
    return it == caps->end() ? &empty : &*it;
}
inline std::optional<BindingRoutePolicy> route_policy(BindingPolicyQuery query) {
    BindingRoutePolicy result;
    auto url = query.url;
    while (!url.empty() && url.back() == '/')
        url.pop_back();
    auto counter_url = url;
    bool key = query.auth == "api_key_ref" && !truth_field(&query.capabilities, "access_profile");
    if (query.transport == "websocket") {
        if (model_in(url, {"https://api.openai.com/v1", "https://api.openai.com/v1/responses",
                           "wss://api.openai.com/v1", "wss://api.openai.com/v1/responses"}))
            counter_url.assign("https://api.openai.com/v1");
        else
            key = false;
    }
    bool responses = query.shape == "openai_response";
    auto const* options = strategy_options(&query.capabilities);
    if (!options->is_object())
        return {};
    for (auto it = options->begin(); it != options->end(); ++it) {
        auto const* name = &it.key();
        if (*name == "always_adaptive") {
            if (query.shape != "anthropic_messages" || !it->is_boolean())
                return {};
        } else if (*name == "max_input" || *name == "standard_input") {
            if (!it->is_number_unsigned())
                return {};
        } else if (*name == "replay_family") {
            if (!responses || !key || url != "https://api.openai.com/v1" || !it->is_string() ||
                trim(it->get<std::string>()).empty())
                return {};
        } else if (*name == "effort_allowed_levels") {
            if (!it->is_array() || it->empty())
                return {};
            for (auto level = (*it).cbegin(); level != (*it).cend(); ++level)
                if (!level->is_string() ||
                    !model_in(level->get<std::string>(),
                              {"off", "minimal", "low", "medium", "high", "xhigh", "max"}))
                    return {};
        } else if (*name == "count_input" || *name == "effort_updates" ||
                   *name == "instructions_are_suffix" || *name == "turn_scoped_instructions") {
            if (!it->is_boolean())
                return {};
            if (*it == true &&
                ((*name == "turn_scoped_instructions" && query.shape != "anthropic_messages") ||
                 (*name == "instructions_are_suffix" && !responses) ||
                 (*name == "effort_updates" &&
                  ((!responses && query.shape != "anthropic_messages") ||
                   truth_field(&query.capabilities, "access_profile")))))
                return {};
        } else
            return {};
    }
    if (truth_field(options, "count_input")) {
        if (!key || !((responses && counter_url == "https://api.openai.com/v1") ||
                      (query.shape == "anthropic_messages" &&
                       model_in(counter_url,
                                {"https://api.anthropic.com", "https://api.anthropic.com/v1"})) ||
                      (query.shape == "gemini_interactions" &&
                       counter_url == "https://generativelanguage.googleapis.com/v1beta")))
            return {};
        result.counter.assign(query.shape);
    }
    bool native_compact =
        key && responses && query.transport == "http" && url == "https://api.openai.com/v1";
    auto strategy = string_field(&query.capabilities, "compaction_strategy", "auto");
    if (query.capabilities.contains("compaction_strategy") &&
        !query.capabilities.at("compaction_strategy").is_string())
        return {};
    if (strategy == "auto")
        strategy.assign("semantic_checkpoint");
    bool claude = key && query.shape == "anthropic_messages" && query.transport == "http" &&
                  model_in(url, {"https://api.anthropic.com", "https://api.anthropic.com/v1"});
    if (strategy != "semantic_checkpoint" && !(strategy == "openai_responses" && native_compact) &&
        !(strategy == "anthropic_messages" && claude))
        return {};
    if (strategy == "anthropic_messages") {
        if (options->contains("count_input") && !truth_field(options, "count_input"))
            return {};
        result.counter.assign(query.shape);
    }
    result.compact_with_tools = strategy == "anthropic_messages" || strategy == "openai_responses";
    result.compact.assign(transfer::move(strategy));
    result.max_input = options->value("max_input", std::uint64_t{0});
    if (!truth_field(&query.capabilities, "allow_long_context_pricing"))
        result.standard_input = options->value("standard_input", std::uint64_t{0});
    auto configured = integer(&query.capabilities, "physical_context_window", 0);
    if (!configured)
        return {};
    result.physical_window = *configured ? *configured : query.context_window;
    return result;
}
inline BindingStrategyPlan resolve(BindingPolicyQuery query) noexcept {
    auto refuse = [](std::string why) {
        BindingStrategyPlan value;
        value.diagnostic.assign(transfer::move(why));
        return value;
    };
    if (!query.capabilities.is_object())
        return refuse("invalid native endpoint capabilities");
    auto route = route_policy(query);
    const bool valid_route = route.has_value();
    BindingStrategyPlan result{.route = route ? *transfer::move(route) : BindingRoutePolicy{}};
    auto options = query.capabilities.value("prompt_cache", J::object());
    if (options.is_null())
        wire_json::replace(&options, J::object());
    if (!options.is_object())
        return refuse("prompt_cache must be an object");
    if (!declared_paid_terms(&options))
        return refuse("invalid paid cache terms");
    if (auto ttl = options.find("reminder_ttl_seconds");
        ttl != options.end() && !ttl->is_null() &&
        (!ttl->is_number_integer() ||
         (!ttl->is_number_unsigned() && ttl->get<std::int64_t>() <= 0) || *ttl == 0))
        return refuse("reminder_ttl_seconds must be a positive integer");
    std::string explicit_d = "none", implicit_d = "none";
    auto shape = query.shape, provider = lower(trim(query.provider));
    bool responses = shape == "openai_response", completion = shape == "openai_completion",
         messages = shape == "anthropic_messages", gemini = shape == "gemini_interactions";
    auto configured = string_field(&options, "protocol");
    if (options.contains("protocol") && !options.at("protocol").is_null()) {
        if (configured == "general" || configured == "none") {
        } else if (configured == "openai_responses_explicit" && responses) {
            explicit_d.assign(configured);
            implicit_d.assign("openai_automatic");
        } else if (configured == "openai_chat_explicit" && completion) {
            explicit_d.assign(configured);
            implicit_d.assign("openai_automatic");
        } else if (configured == "openrouter_openai_explicit" && (responses || completion)) {
            explicit_d.assign(configured);
            implicit_d.assign("openrouter_automatic");
        } else if (configured == "openrouter_anthropic_explicit" && messages) {
            explicit_d.assign(configured);
            implicit_d.assign("openrouter_automatic");
        } else if (configured == "anthropic_explicit" && messages) {
            explicit_d.assign(configured);
        } else if (configured == "openrouter_anthropic_automatic" && messages)
            implicit_d.assign(configured);
        else if ((configured == "openai_automatic" || configured == "openrouter_automatic") &&
                 (responses || completion))
            implicit_d.assign(configured);
        else
            return refuse("cache protocol does not support endpoint shape");
    } else if (!gemini) {
        bool gateway = provider == "openrouter" || host(query.url) == "openrouter.ai";
        bool openai = provider == "openai" || provider == "chatgpt";
        if (gateway)
            implicit_d.assign("openrouter_automatic");
        else if (openai)
            implicit_d.assign("openai_automatic");
        if (messages && (gateway || provider == "anthropic"))
            explicit_d.assign(gateway ? "openrouter_anthropic_explicit" : "anthropic_explicit");
        else if ((responses || completion) && (gateway || openai))
            explicit_d.assign(gateway     ? "openrouter_openai_explicit"
                              : responses ? "openai_responses_explicit"
                                          : "openai_chat_explicit");
    }
    std::string mode = "implicit", profile = trim(string_field(&options, "cache_profile")), legacy;
    if (false_field(&options, "enabled"))
        mode.assign("disabled");
    else if (options.contains("mode"))
        mode.assign(string_field(&options, "mode"));
    else if (!profile.empty()) {
        if (!explicit_openai(explicit_d))
            return refuse("cache_profile requires supported OpenAI cache endpoint");
        std::string profile_d;
        if (profile == "openai_explicit_economic_v1") {
            mode.assign("explicit");
            profile_d.assign("openai_responses_explicit");
            legacy.assign("openai_session_chase_tail_v2");
        } else if (profile == "openrouter_astra_legacy_explicit") {
            mode.assign("explicit");
            profile_d.assign("openrouter_openai_explicit");
            legacy.assign("openai_session_chase_tail_v2");
        } else if (profile == "openrouter_astra_provider_implicit") {
            mode.assign("implicit");
            profile_d.assign("openrouter_automatic");
            legacy.assign("provider_implicit");
        } else if (profile == "openrouter_astra_hybrid_anchor") {
            mode.assign("hybrid");
            profile_d.assign("openrouter_automatic");
            legacy.assign("fixed_anchors");
        } else
            return refuse("unknown cache_profile");
        auto dialect = string_field(&options, "dialect");
        if (!dialect.empty() && dialect != profile_d && dialect != explicit_d)
            return refuse("cache_profile conflicts with explicit dialect");
        result.profile_id.assign(profile);
    } else if (truth_field(&options, "dialect")) {
        auto dialect = string_field(&options, "dialect");
        if (dialect == "none")
            mode.assign("disabled");
        else if (explicit_openai(dialect) || explicit_anthropic(dialect)) {
            if (explicit_d != dialect)
                return refuse("cache dialect does not match endpoint protocol");
            mode.assign("explicit");
        } else if (automatic(dialect))
            mode.assign("implicit");
        else
            return refuse("unknown cache dialect");
    }
    if (mode == "hybrid" && !explicit_openai(explicit_d))
        return refuse("cache mode unavailable");
    if (mode == "explicit" && !explicit_openai(explicit_d) && !explicit_anthropic(explicit_d))
        return refuse("cache mode unavailable");
    if (mode != "disabled" && mode != "implicit" && mode != "hybrid" && mode != "explicit")
        return refuse("cache mode unavailable");
    if (options.contains("mode") && mode == "disabled" && !false_field(&options, "enabled"))
        return refuse("cache mode unavailable");
    auto dialect = mode == "disabled" ? "none" : mode == "implicit" ? implicit_d : explicit_d;
    result.mode.assign(mode);
    result.dialect.assign(dialect);
    auto raw_profile = string_field(&options, "cache_profile");
    if (truth_field(&options, "cache_profile") && !options.at("cache_profile").is_string())
        return refuse("invalid cache profile identity");
    result.affinity.assign("none");
    result.affinity_profile.assign(raw_profile);
    if (mode == "disabled" ||
        (mode == "implicit" && (dialect == "none" || dialect == "openrouter_anthropic_automatic")))
        result.affinity_profile.clear();
    else if (mode == "implicit") {
        if (dialect == "openai_automatic")
            result.affinity.assign("key");
        else if (dialect == "openrouter_automatic")
            result.affinity.assign(result.profile_id.empty() ? "session" : "key_session");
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
                    !truth_field(&query.capabilities, "access_profile")
                ? 52u
                : 4u;
        result.marker.emplace(BindingMarker{gateway, mode == "hybrid" ? 2u : limit});
        result.affinity.assign(gateway ? "key_session" : "key");
    } else if (mode == "explicit" && messages && explicit_anthropic(dialect)) {
        bool gateway = dialect == "openrouter_anthropic_explicit";
        auto minimum = integer(&options, "minimum_tokens", query.minimum),
             threshold = integer(&options, "net_threshold_tokens", query.threshold);
        auto read = real(&options, "read_multiplier", .1),
             anchor = real(&options, "anchor_write_multiplier", 2.),
             frontier = real(&options, "frontier_write_multiplier",
                             real(&options, "write_multiplier", 1.25));
        if (!minimum || !threshold || !std::isfinite(read) || !std::isfinite(anchor) ||
            !std::isfinite(frontier))
            return refuse("unrepresentable native Anthropic economics");
        auto generation = string_field(&options, "generation", "0");
        result.economic.emplace(BindingEconomics{gateway, *minimum, *threshold, read, anchor,
                                                 frontier, generation.empty() ? "0" : generation});
        result.affinity.assign(gateway ? "session" : "none");
    } else
        return refuse("unsupported explicit cache policy");
    result.strategy.assign(mode == "explicit" && !result.economic ? "openai_session_chase_tail_v2"
                           : mode == "hybrid"                     ? "fixed_anchors"
                                                                  : legacy);
    if (!valid_route)
        return refuse("invalid native compact route policy");
    result.valid = true;
    return result;
}
}
}
