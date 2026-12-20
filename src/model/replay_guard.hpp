#pragma once
#include "pal_native/compact_request.hpp"
#include "pal_native/replay_policy_values.hpp"
#include <algorithm>
#include <set>
#include <map>

namespace pal::native_v1::model::replay {
// Only detached route/validation evidence is cached. No payload or borrowed
// message crosses its native batch owner.
enum class Issue { none, effort_binding, window_schema, window_origin, opaque_binding, payload };
struct Effort {
    Binding binding;
    std::string origin, level;
    auto operator<=>(Effort const&) const = default;
};
inline std::string text(ir::Json const& object, char const* key) {
    if (!object.is_object())
        return {};
    auto item = object.find(key);
    return item != object.end() && item->is_string() ? item->get<std::string>() : std::string{};
}
inline bool has_text(ir::Json const& object, char const* key) {
    auto item = object.find(key);
    return item != object.end() && item->is_string() &&
           item->get_ref<std::string const&>().find_first_not_of(" \t\r\n\v\f") !=
               std::string::npos;
}
struct LegacyGuard {
    Policy policy;
    bool check_route, check_payload;
};
inline ir::Result<LegacyGuard> decode_policy(std::string const& encoded) {
    auto parsed = ir::parse_json(encoded);
    if (auto* error = std::get_if<ir::Error>(&parsed))
        return *error;
    auto value = std::move(std::get<0>(parsed));
    auto invalid = [] { return ir::Error{ir::ErrorKind::schema, "invalid native replay policy"}; };
    if (!value.is_object() || value.size() != 10)
        return invalid();
    Policy p;
    p.target = {text(value, "wire_shape"), text(value, "endpoint_id"), text(value, "model_id")};
    p.origin = text(value, "route_origin");
    if (p.target.shape.empty() || p.target.endpoint.empty() || p.target.model.empty() ||
        p.origin.empty())
        return invalid();
    auto accepted = value.find("bindings"), aliases = value.find("aliases"),
         levels = value.find("thinking_levels");
    auto updates = value.find("effort_updates"), route = value.find("check_route"),
         payload = value.find("check_payload");
    if (accepted == value.end() || !accepted->is_array() || aliases == value.end() ||
        !aliases->is_array() || levels == value.end() || !levels->is_array() ||
        updates == value.end() || !updates->is_boolean() || route == value.end() ||
        !route->is_boolean() || payload == value.end() || !payload->is_boolean())
        return invalid();
    for (auto const& item : *accepted) {
        if (!item.is_array() || item.size() != 3 ||
            !std::all_of(item.begin(), item.end(), [](auto const& v) { return v.is_string(); }))
            return invalid();
        p.accepted.insert(
            {item[0].get<std::string>(), item[1].get<std::string>(), item[2].get<std::string>()});
    }
    for (auto const& item : *aliases) {
        if (!item.is_string())
            return invalid();
        p.aliases.insert(item.get<std::string>());
    }
    for (auto const& item : *levels) {
        if (!item.is_string())
            return invalid();
        p.levels.insert(item.get<std::string>());
    }
    p.updates = updates->get<bool>();
    return LegacyGuard{std::move(p), route->get<bool>(), payload->get<bool>()};
}
inline bool contains_opaque(ir::Json const& value) {
    if (value.is_object()) {
        auto kind = value.find("type");
        if (kind != value.end() && (*kind == "reasoning" || *kind == "thinking" ||
                                    *kind == "redacted_thinking" || *kind == "thought"))
            return true;
        for (auto key :
             {"encrypted_content", "reasoning", "reasoning_content", "reasoning_details"})
            if (value.contains(key))
                return true;
    } else if (!value.is_array())
        return false;
    return std::any_of(value.begin(), value.end(), contains_opaque);
}
inline bool has_opaque(ir::MessageView message) {
    for (auto const& part : message.parts)
        if (auto* reasoning = std::get_if<ir::Reasoning>(&part);
            reasoning && !reasoning->text.empty())
            return true;
    return message.replay && message.read_replay([](ir::Replay const& value) {
        return contains_opaque(value.payload);
    });
}
inline bool window_output(ir::Json const& output) {
    if (!output.is_array() || output.empty())
        return false;
    bool encrypted = false;
    std::set<std::string_view> pending;
    for (auto const& item : output) {
        if (!item.is_object())
            return false;
        auto kind = item.find("type");
        if (kind == item.end())
            continue;
        if (*kind == "compaction") {
            if (!has_text(item, "encrypted_content"))
                return false;
            encrypted = true;
        } else if (*kind == "function_call" || *kind == "function_call_output") {
            if (!has_text(item, "call_id"))
                return false;
            std::string_view id = item.at("call_id").get_ref<std::string const&>();
            if (*kind == "function_call") {
                if (!pending.insert(id).second)
                    return false;
            } else if (!pending.erase(id))
                return false;
        }
    }
    return encrypted && pending.empty();
}
// Only the paid hot carrier requires a text-only source. A standalone
// compact window is provider replay data and never grants tool execution.
inline bool ordinary_window_output(ir::Json const& output) {
    if (!window_output(output))
        return false;
    for (auto const& item : output) {
        auto kind = text(item, "type");
        if (kind == "compaction" || kind == "reasoning")
            continue;
        if (kind != "message")
            return false;
        auto role = text(item, "role");
        if (role != "user" && role != "assistant")
            return false;
        auto content = item.find("content");
        if (content == item.end())
            return false;
        if (content->is_string())
            continue;
        if (!content->is_array())
            return false;
        for (auto const& part : *content) {
            auto type = text(part, "type");
            if (type != "input_text" && type != "output_text" && type != "text" &&
                type != "refusal")
                return false;
        }
    }
    return true;
}
inline bool window_schema(ir::Replay const& replay) {
    auto marker = replay.payload.find("_pal_compaction"), output = replay.payload.find("output");
    return replay.shape.value == "openai_response" && marker != replay.payload.end() &&
           marker->is_object() && marker->contains("version") && marker->at("version") == 1 &&
           has_text(*marker, "origin") && output != replay.payload.end() && window_output(*output);
}
// The detached successor consists of a fixed preamble followed by an
// optional ordinary human R. Return the exact continuity insertion point;
// this is a wire-layout check, not authority over an active turn.
inline std::optional<std::size_t> ordinary_successor_layout(ir::FrozenInput const& input) {
    if (!input)
        return {};
    std::size_t fixed = 0;
    bool right = false;
    for (auto slice : input->slices())
        for (auto message : slice.messages()) {
            if (message.instruction_scope != ir::Scope::persistent ||
                message.state != ir::State::complete || message.replay ||
                !message.valid_model_controls() || message.continuity_start() ||
                message.malformed_effort_update())
                return {};
            if (message.role == ir::Role::system || message.role == ir::Role::developer) {
                if (right || message.prompt_region != ir::Region::stable_system ||
                    message.has_effort_update())
                    return {};
                ++fixed;
            } else {
                if (message.role != ir::Role::user ||
                    message.prompt_region == ir::Region::stable_system ||
                    message.prompt_region == ir::Region::settled_history)
                    return {};
                right = true;
            }
            for (auto const& part : message.parts)
                if (!std::holds_alternative<ir::Text>(part))
                    return {};
        }
    return fixed;
}
inline bool ordinary_compact_source(ir::FrozenInput const& prefix) {
    if (!prefix || !prefix->count)
        return false;
    for (auto slice : prefix->slices())
        for (auto message : slice.messages()) {
            if (message.role == ir::Role::tool || message.state != ir::State::complete)
                return false;
            for (auto const& part : message.parts)
                if (!std::holds_alternative<ir::Text>(part) &&
                    !std::holds_alternative<ir::Reasoning>(part))
                    return false;
            if (message.replay && !message.read_replay([](ir::Replay const& value) {
                    if (!value.payload.contains("_pal_compaction"))
                        return true;
                    return window_schema(value) && ordinary_window_output(value.payload["output"]);
                }))
                return false;
        }
    return true;
}
// A detached Compact may summarize settled inline result history as data.
// Local physical references are custody metadata, never content to read.
// The resident separately verifies their retirement/retained owners.
// There is no tool surface or invocation grant. The paid carrier retains its
// narrower admission. Preserve the complete provider window on re-compaction.
inline bool closed_inline_compact_source(ir::FrozenInput const& prefix) {
    if (!prefix || !prefix->count)
        return false;
    std::map<std::string, std::string, std::less<>> pending;
    for (auto slice : prefix->slices())
        for (auto message : slice.messages()) {
            if (message.state != ir::State::complete)
                return false;
            bool tool_message = message.role == ir::Role::tool;
            if (!tool_message && !pending.empty())
                return false;
            bool has_call = false, has_result = false;
            for (auto const& part : message.parts) {
                if (auto* call = std::get_if<ir::ToolCall>(&part)) {
                    if (message.role != ir::Role::assistant || call->call_id.empty() ||
                        call->name.empty() || !pending.emplace(call->call_id, call->name).second)
                        return false;
                    has_call = true;
                } else if (auto* result = std::get_if<ir::ToolResult>(&part)) {
                    auto found = pending.find(result->call_id);
                    if (!tool_message || found == pending.end() || found->second != result->name ||
                        !result->replay_result_ref.empty())
                        return false;
                    pending.erase(found);
                    has_result = true;
                } else if (tool_message || (!std::holds_alternative<ir::Text>(part) &&
                                            !std::holds_alternative<ir::Reasoning>(part)))
                    return false;
            }
            if ((tool_message && !has_result) || (!tool_message && !has_call && !pending.empty()))
                return false;
            if (message.replay && !message.read_replay([](ir::Replay const& value) {
                    if (!value.payload.contains("_pal_compaction"))
                        return true;
                    return window_schema(value);
                }))
                return false;
        }
    return pending.empty();
}
// The shape payload is accepted solely as replay evidence. No historical
// raw call gets execution authority. Compare its ordered semantic inventory.
template <class Equal> bool payload_valid(ir::MessageView message, Equal equal) {
    return message.read_replay([&](ir::Replay const& replay) {
        auto const& value = replay.payload;
        auto shape = replay.shape.value;
        auto semantic = message.parts.begin();
        auto next_call = [&]() -> ir::ToolCall const* {
            while (semantic != message.parts.end()) {
                auto* call = std::get_if<ir::ToolCall>(&*semantic++);
                if (call)
                    return call;
            }
            return nullptr;
        };
        if (value.contains("_pal_compaction"))
            return window_schema(replay) && !next_call();
        auto accept_call = [&](ir::Json const& object, char const* id_key, ir::Json const& function,
                               char const* argument_key, bool string_arguments) {
            if (!object.is_object() || !function.is_object() || !has_text(object, id_key) ||
                !has_text(function, "name"))
                return false;
            auto* call = next_call();
            if (!call || text(object, id_key) != call->call_id ||
                text(function, "name") != call->name)
                return false;
            auto arguments = function.find(argument_key);
            if (arguments == function.end())
                return false;
            if (!string_arguments)
                return arguments->is_object() && equal(*arguments, call->arguments);
            if (!arguments->is_string())
                return false;
            auto parsed = ir::parse_json(arguments->get_ref<std::string const&>());
            auto* parsed_value = std::get_if<ir::Json>(&parsed);
            return parsed_value && parsed_value->is_object() &&
                   equal(*parsed_value, call->arguments);
        };
        if (shape == "openai_completion") {
            auto validate_message = [&](ir::Json const& item) {
                if (!item.is_object())
                    return false;
                auto calls = item.find("tool_calls");
                if (calls == item.end() || calls->is_null())
                    return true;
                if (!calls->is_array())
                    return false;
                for (auto const& call : *calls)
                    if (!call.is_object() || !call.contains("function") ||
                        !accept_call(call, "id", call.at("function"), "arguments", true))
                        return false;
                return true;
            };
            if (auto messages = value.find("messages"); messages != value.end()) {
                if (!messages->is_array())
                    return false;
                for (auto const& item : *messages)
                    if (!validate_message(item))
                        return false;
            } else if (!value.contains("message") || !validate_message(value.at("message")))
                return false;
        } else if (shape == "openai_response" || shape == "anthropic_messages" ||
                   shape == "gemini_interactions") {
            auto key = shape == "openai_response"      ? "output"
                       : shape == "anthropic_messages" ? "content"
                                                       : "steps";
            auto items = value.find(key);
            if (items == value.end() || !items->is_array() ||
                (shape == "gemini_interactions" && items->empty()))
                return false;
            for (auto const& item : *items) {
                if (!item.is_object())
                    return false;
                auto kind = text(item, "type");
                if (shape == "openai_response") {
                    if (kind == "reasoning") {
                        if (!has_text(item, "encrypted_content"))
                            return false;
                    } else if (kind == "function_call") {
                        if (!accept_call(item, "call_id", item, "arguments", true))
                            return false;
                    } else if (kind != "message" && kind != "summary")
                        return false;
                } else if (shape == "anthropic_messages") {
                    if (kind == "thinking") {
                        if (!has_text(item, "signature"))
                            return false;
                    } else if (kind == "tool_use") {
                        if (!accept_call(item, "id", item, "input", false))
                            return false;
                    } else if (kind != "redacted_thinking" && kind != "text")
                        return false;
                } else {
                    if (kind == "function_call") {
                        if (!accept_call(item, "id", item, "arguments", false))
                            return false;
                    } else if (kind != "thought" && kind != "model_output")
                        return false;
                }
            }
        } else
            return false;
        return !next_call();
    });
}
struct HistoryFacts {
    bool incomplete = false, invalid_context = false, scoped = false, invalid_part = false,
         image = false, unbound_reasoning = false;
    bool effort = false, invalid_private_recovery = false, private_recovery = false;
    std::set<Binding> bindings, private_bindings;

    void add(ir::MessageView message) {
        incomplete |= message.state != ir::State::complete;
        if (message.instruction_scope != ir::Scope::persistent) {
            scoped = true;
            invalid_part |= message.role != ir::Role::system && message.role != ir::Role::developer;
        }
        invalid_context |= message.has_invalid_context_identity();
        effort |= message.has_effort_update();
        bool recover = message.recovery_replay() != ir::RecoveryReplay::none;
        if (recover) {
            private_recovery = true;
            invalid_private_recovery |= message.recovery_replay() != ir::RecoveryReplay::preserve ||
                                        message.role != ir::Role::assistant || !message.replay ||
                                        message.prompt_region == ir::Region::stable_system ||
                                        message.prompt_region == ir::Region::settled_history;
        }
        if (message.replay) {
            message.read_replay([&](ir::Replay const& replay) {
                Binding binding{replay.shape.value, replay.endpoint_id, replay.model_id};
                bindings.insert(binding);
                if (recover)
                    private_bindings.insert(std::move(binding));
            });
        }
        for (auto const& part : message.parts) {
            if (std::holds_alternative<ir::Image>(part)) {
                image = true;
                invalid_part |= message.role != ir::Role::user;
            } else if (std::holds_alternative<ir::Reasoning>(part))
                unbound_reasoning |= !message.replay;
            else if (!std::holds_alternative<ir::Text>(part) &&
                     !std::holds_alternative<ir::ToolCall>(part) &&
                     !std::holds_alternative<ir::ToolResult>(part))
                invalid_part = true;
        }
    }
    void merge(HistoryFacts const& other) {
        incomplete |= other.incomplete;
        invalid_context |= other.invalid_context;
        scoped |= other.scoped;
        invalid_part |= other.invalid_part;
        image |= other.image;
        unbound_reasoning |= other.unbound_reasoning;
        effort |= other.effort;
        invalid_private_recovery |= other.invalid_private_recovery;
        private_recovery |= other.private_recovery;
        bindings.insert(other.bindings.begin(), other.bindings.end());
        private_bindings.insert(other.private_bindings.begin(), other.private_bindings.end());
    }
    [[nodiscard]] std::string_view issue(Policy const& policy,
                                         HistoryAdmission admission) const noexcept {
        if (incomplete)
            return "unclosed message";
        if (invalid_context)
            return "invalid authored context identity";
        if (invalid_part)
            return "unsupported semantic message part or scope";
        if (scoped && !admission.scoped)
            return "scoped instruction not supported";
        if (image && !admission.vision)
            return "image input not supported";
        if (unbound_reasoning && !admission.unbound_reasoning)
            return "unbound reasoning not supported";
        if (effort && !admission.effort)
            return "effort update not supported";
        if (invalid_private_recovery || (private_recovery && !admission.private_recovery))
            return "invalid private recovery replay";
        for (auto const& binding : private_bindings)
            if (binding != policy.target)
                return "private recovery binding mismatch";
        for (auto const& binding : bindings)
            if (binding != policy.target && !policy.accepted.contains(binding))
                return "history replay binding mismatch";
        return {};
    }
};
struct Summary {
    HistoryFacts history;
    std::set<Effort> efforts;
    struct RouteFact {
        Binding binding;
        std::string window_origin;
        bool window = false, valid_window = true, opaque = false;
        auto operator<=>(RouteFact const&) const = default;
    };
    // Preserve the first occurrence of each distinct route/marker fact,
    // not one copy of every opaque item in settled history.
    std::vector<RouteFact> routes;
    bool valid_payload = true, invalid_payload_window = false, malformed_effort = false;
    template <class Equal> void add(ir::MessageView message, Equal equal) {
        history.add(message);
        malformed_effort |= message.malformed_effort_update();
        (void)message.read_effort(false, [&](ir::EffortUpdate const& effort) {
            efforts.insert({{effort.wire_shape, effort.endpoint_id, effort.model_id},
                            effort.route_origin,
                            effort.effort});
            return true;
        });
        if (!message.replay)
            return;
        message.read_replay([&](ir::Replay const& replay) {
            bool window = replay.payload.contains("_pal_compaction"), opaque = has_opaque(message);
            if (!window && !opaque)
                return;
            RouteFact fact{{replay.shape.value, replay.endpoint_id, replay.model_id},
                           {},
                           window,
                           true,
                           opaque};
            if (window) {
                fact.valid_window = window_schema(replay);
                if (fact.valid_window)
                    fact.window_origin = text(replay.payload.at("_pal_compaction"), "origin");
            }
            if (opaque && window && !fact.valid_window)
                invalid_payload_window = true;
            if (std::find(routes.begin(), routes.end(), fact) == routes.end())
                routes.push_back(std::move(fact));
            if (opaque && valid_payload && !payload_valid(message, equal))
                valid_payload = false;
        });
    }
    Issue effort_issue(Policy const& policy) const {
        if (malformed_effort)
            return Issue::effort_binding;
        for (auto const& mark : efforts) {
            if (!policy.updates || !policy.levels.contains(mark.level) ||
                mark.binding.shape != policy.target.shape ||
                mark.binding.model != policy.target.model ||
                (!mark.origin.empty() && mark.origin != policy.origin))
                return Issue::effort_binding;
            if (mark.binding.endpoint != policy.target.endpoint &&
                (!policy.aliases.contains(mark.binding.endpoint) ||
                 !policy.accepted.contains(mark.binding)))
                return Issue::effort_binding;
        }
        return Issue::none;
    }
    Issue route_issue(Policy const& policy) const {
        for (auto const& fact : routes) {
            if (fact.window) {
                if (!fact.valid_window)
                    return Issue::window_schema;
                if (fact.window_origin != policy.origin)
                    return Issue::window_origin;
            }
            if (fact.opaque && fact.binding != policy.target &&
                !policy.accepted.contains(fact.binding))
                return Issue::opaque_binding;
        }
        return Issue::none;
    }
};
}
