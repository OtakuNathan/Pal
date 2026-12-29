#pragma once
#include "../include/pal_native/transfer.hpp"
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
    friend auto operator<=>(Effort, Effort) = default;
};
inline std::string text(ir::Json const* object, char const* key) {
    if (!object->is_object())
        return {};
    auto item = object->find(key);
    return item != object->end() && item->is_string() ? item->get<std::string>() : std::string{};
}
inline bool has_text(ir::Json const* object, char const* key) {
    auto item = object->find(key);
    return item != object->end() && item->is_string() &&
           item->get_ref<std::string const&>().find_first_not_of(" \t\r\n\v\f") !=
               std::string::npos;
}
struct LegacyGuard {
    Policy policy;
    bool check_route, check_payload;
};
inline ir::Result<LegacyGuard> decode_policy(std::string_view encoded) {
    auto parsed = ir::parse_json(encoded);
    if (std::holds_alternative<ir::Error>(parsed))
        return std::get<ir::Error>(transfer::move(parsed));
    auto value = std::get<0>(transfer::move(parsed));
    auto invalid = [] { return ir::Error{ir::ErrorKind::schema, "invalid native replay policy"}; };
    if (!value.is_object() || value.size() != 10)
        return invalid();
    Policy p{{text(&value, "wire_shape"), text(&value, "endpoint_id"), text(&value, "model_id")},
             text(&value, "route_origin"),
             {},
             {},
             {}};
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
    for (auto item = (*accepted).cbegin(); item != (*accepted).cend(); ++item) {
        if (!item->is_array() || item->size() != 3 || !(*item)[0].is_string() ||
            !(*item)[1].is_string() || !(*item)[2].is_string())
            return invalid();
        p.accepted.insert({(*item)[0].get<std::string>(), (*item)[1].get<std::string>(),
                           (*item)[2].get<std::string>()});
    }
    for (auto item = (*aliases).cbegin(); item != (*aliases).cend(); ++item) {
        if (!item->is_string())
            return invalid();
        p.aliases.insert(item->get<std::string>());
    }
    for (auto item = (*levels).cbegin(); item != (*levels).cend(); ++item) {
        if (!item->is_string())
            return invalid();
        p.levels.insert(item->get<std::string>());
    }
    p.updates = updates->get<bool>();
    return LegacyGuard{transfer::move(p), route->get<bool>(), payload->get<bool>()};
}
inline bool contains_opaque(ir::Json const* value) {
    if (value->is_object()) {
        auto kind = value->find("type");
        if (kind != value->end() && (*kind == "reasoning" || *kind == "thinking" ||
                                     *kind == "redacted_thinking" || *kind == "thought"))
            return true;
        for (auto key :
             {"encrypted_content", "reasoning", "reasoning_content", "reasoning_details"})
            if (value->contains(key))
                return true;
    } else if (!value->is_array())
        return false;
    for (auto item = value->begin(); item != value->end(); ++item)
        if (contains_opaque(&*item))
            return true;
    return false;
}
inline bool has_opaque(ir::MessageView message) {
    for (auto part = message.parts.begin(); part != message.parts.end(); ++part)
        if (auto* reasoning = std::get_if<ir::Reasoning>(&*part);
            reasoning && !reasoning->text.empty())
            return true;
    return message.replay && message.read_replay([](ir::Replay const* value) {
        return contains_opaque(&value->payload);
    });
}
inline bool window_output(ir::Json const* output, std::string_view shape) {
    if (shape == "anthropic_messages")
        return output->is_array() && output->size() == 1 && output->front().is_object() &&
               output->front().contains("type") && output->front().at("type") == "compaction" &&
               has_text(&output->front(), "content") && has_text(&output->front(), "signature");
    if (shape != "openai_response")
        return false;
    if (!output->is_array() || output->empty())
        return false;
    bool encrypted = false;
    std::set<std::string_view> pending;
    for (auto item = (*output).cbegin(); item != (*output).cend(); ++item) {
        if (!item->is_object())
            return false;
        auto kind = item->find("type");
        if (kind == item->end())
            continue;
        if (*kind == "compaction") {
            if (!has_text(&*item, "encrypted_content"))
                return false;
            encrypted = true;
        } else if (*kind == "function_call" || *kind == "function_call_output") {
            if (!has_text(&*item, "call_id"))
                return false;
            std::string_view id = item->at("call_id").get_ref<std::string const&>();
            if (*kind == "function_call") {
                if (!pending.insert(id).second)
                    return false;
            } else if (!pending.erase(id))
                return false;
        }
    }
    return encrypted && pending.empty();
}
inline bool window_output(ir::Json const* output) {
    return window_output(output, "openai_response");
}
inline bool window_schema(ir::Replay const* replay) {
    auto marker = replay->payload.find("_pal_compaction"), output = replay->payload.find("output");
    return marker != replay->payload.end() && marker->is_object() && marker->contains("version") &&
           marker->at("version") == 1 && has_text(&*marker, "origin") &&
           output != replay->payload.end() && window_output(&*output, replay->shape.value);
}
// The detached successor consists of a fixed preamble followed by an
// optional ordinary human R. Return the exact continuity insertion point;
// this is a wire-layout check, not authority over an active turn.
inline std::optional<std::size_t>
ordinary_successor_layout(ir::FrozenInput const input, std::optional<HistoryAdmission> admission) {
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
            // Only the model host has the pinned endpoint policy. Other callers
            // check the placement of the seed before splicing the same frozen R.
            for (auto part = message.parts.begin(); part != message.parts.end(); ++part) {
                if (std::holds_alternative<ir::Text>(*part))
                    continue;
                if (!right || !std::holds_alternative<ir::Image>(*part) ||
                    (admission && !admission->vision))
                    return {};
            }
        }
    return fixed;
}
inline std::optional<std::size_t> ordinary_successor_layout(ir::FrozenInput input) {
    return ordinary_successor_layout(input, {});
}
// A detached compact request replays closed tool exchanges as data. The
// selected endpoint owns modality admission, including vision support.
// Hot carriers additionally prove the exact marked prefix at submission.
inline std::string_view compact_source_issue(ir::FrozenInput const prefix) {
    if (!prefix || !prefix->count)
        return "compact source is empty";
    std::map<std::string, std::string, std::less<>> pending;
    for (auto slice : prefix->slices())
        for (auto message : slice.messages()) {
            if (message.state != ir::State::complete)
                return "compact source contains an incomplete message";
            bool tool_message = message.role == ir::Role::tool;
            if (!tool_message && !pending.empty())
                return "compact tool batch is missing results";
            if (tool_message && message.parts.empty())
                return "compact tool message has no result";
            for (auto part = message.parts.begin(); part != message.parts.end(); ++part) {
                if (auto* call = std::get_if<ir::ToolCall>(&*part)) {
                    if (message.role != ir::Role::assistant || call->call_id.empty() ||
                        call->name.empty())
                        return "invalid compact tool call identity or role";
                    if (!pending.emplace(call->call_id, call->name).second)
                        return "duplicate compact tool call";
                } else if (auto* result = std::get_if<ir::ToolResult>(&*part)) {
                    auto found = pending.find(result->call_id);
                    if (!tool_message || found == pending.end())
                        return "compact result has no matching tool call";
                    if (found->second != result->name)
                        return "compact result tool name mismatch";
                    if (!result->replay_result_ref.empty())
                        return "compact tool result needs external replay material";
                    pending.erase(found);
                } else if (tool_message)
                    return "compact tool message contains non-result data";
                else if (std::holds_alternative<ir::Image>(*part)) {
                    if (message.role != ir::Role::user)
                        return "compact image requires a user message";
                } else if (!std::holds_alternative<ir::Text>(*part) &&
                           !std::holds_alternative<ir::Reasoning>(*part))
                    return "compact source contains an unresolved part";
            }
            if (message.replay && !message.read_replay([](ir::Replay const* value) {
                    return !value->payload.contains("_pal_compaction") || window_schema(value);
                }))
                return "invalid compact replay window";
        }
    if (!pending.empty())
        return "compact tool batch is missing results";
    return {};
}
// The shape payload is accepted solely as replay evidence. No historical
// raw call gets execution authority. Compare its ordered semantic inventory.
template <class Equal> bool payload_valid(ir::MessageView message, Equal equal) {
    return message.read_replay([source = &message, equal](ir::Replay const* replay) {
        auto const* value = &replay->payload;
        std::string_view shape = replay->shape.value;
        struct Calls {
            std::span<ir::Part const> parts;
            std::size_t index = 0;
            ir::ToolCall const* next() {
                while (index < parts.size()) {
                    auto* call = std::get_if<ir::ToolCall>(&parts[index++]);

                    if (call)
                        return call;
                }
                return nullptr;
            }
        };
        Calls calls{source->parts};
        if (value->contains("_pal_compaction"))
            return window_schema(replay) && !calls.next();
        auto accept_call = [cursor = &calls, equal](
                               ir::Json const* object, char const* id_key, ir::Json const* function,
                               char const* argument_key, bool string_arguments) {
            if (!object->is_object() || !function->is_object() || !has_text(object, id_key) ||
                !has_text(function, "name"))
                return false;
            auto* call = cursor->next();
            if (!call || text(object, id_key) != call->call_id ||
                text(function, "name") != call->name)
                return false;
            auto arguments = function->find(argument_key);
            if (arguments == function->end())
                return false;
            if (!string_arguments)
                return arguments->is_object() && equal(&*arguments, &call->arguments);
            if (!arguments->is_string())
                return false;
            auto parsed = ir::parse_json(arguments->get_ref<std::string const&>());
            auto* parsed_value = std::get_if<ir::Json>(&parsed);
            return parsed_value && parsed_value->is_object() &&
                   equal(parsed_value, &call->arguments);
        };
        if (shape == "openai_completion") {
            auto validate_message = [accept_call](ir::Json const* item) {
                if (!item->is_object())
                    return false;
                auto calls = item->find("tool_calls");
                if (calls == item->end() || calls->is_null())
                    return true;
                if (!calls->is_array())
                    return false;
                for (auto call = (*calls).cbegin(); call != (*calls).cend(); ++call)
                    if (!call->is_object() || !call->contains("function") ||
                        !accept_call(&*call, "id", &call->at("function"), "arguments", true))
                        return false;
                return true;
            };
            if (auto messages = value->find("messages"); messages != value->end()) {
                if (!messages->is_array())
                    return false;
                for (auto item = (*messages).cbegin(); item != (*messages).cend(); ++item)
                    if (!validate_message(&*item))
                        return false;
            } else if (!value->contains("message") || !validate_message(&value->at("message")))
                return false;
        } else if (shape == "openai_response" || shape == "anthropic_messages" ||
                   shape == "gemini_interactions") {
            auto key = shape == "openai_response"      ? "output"
                       : shape == "anthropic_messages" ? "content"
                                                       : "steps";
            auto items = value->find(key);
            if (items == value->end() || !items->is_array() ||
                (shape == "gemini_interactions" && items->empty()))
                return false;
            for (auto item = (*items).cbegin(); item != (*items).cend(); ++item) {
                if (!item->is_object())
                    return false;
                auto kind = text(&*item, "type");
                if (shape == "openai_response") {
                    if (kind == "reasoning") {
                        if (!has_text(&*item, "encrypted_content"))
                            return false;
                    } else if (kind == "function_call") {
                        if (!accept_call(&*item, "call_id", &*item, "arguments", true))
                            return false;
                    } else if (kind != "message" && kind != "summary")
                        return false;
                } else if (shape == "anthropic_messages") {
                    if (kind == "thinking") {
                        if (!has_text(&*item, "signature"))
                            return false;
                    } else if (kind == "tool_use") {
                        if (!accept_call(&*item, "id", &*item, "input", false))
                            return false;
                    } else if (kind != "redacted_thinking" && kind != "text")
                        return false;
                } else {
                    if (kind == "function_call") {
                        if (!accept_call(&*item, "id", &*item, "arguments", false))
                            return false;
                    } else if (kind != "thought" && kind != "model_output")
                        return false;
                }
            }
        } else
            return false;
        return !calls.next();
    });
}
struct ReplayNeed {
    Binding binding;
    bool window, reasoning;
    std::string origin;
    friend auto operator<=>(ReplayNeed, ReplayNeed) = default;
};
inline ReplayNeed requirement(ir::Replay const* item) {
    auto marker = item->payload.find("_pal_compaction");
    bool window = marker != item->payload.end();
    bool reasoning = false;
    if (!window)
        reasoning = contains_opaque(&item->payload);
    else if (auto output = item->payload.find("output");
             output != item->payload.end() && output->is_array())
        for (auto it = output->cbegin(); it != output->cend(); ++it)
            if (text(&*it, "type") != "compaction" && contains_opaque(&*it))
                reasoning = true;
    return {{item->shape.value, item->endpoint_id, item->model_id},
            window,
            reasoning,
            window ? text(&*marker, "origin") : std::string{}};
}
inline bool permits(ReplayNeed const* need, ReplayEdge const* edge) noexcept {
    if (!edge || edge->source != need->binding)
        return false;
    if (need->reasoning && !edge->reasoning)
        return false;
    if (need->window)
        return edge->compaction && !need->origin.empty() && need->origin == edge->origin;
    return edge->history;
}
struct HistoryFacts {
    bool incomplete = false, invalid_context = false, scoped = false, invalid_part = false,
         image = false, unbound_reasoning = false;
    bool effort = false, invalid_private_recovery = false, private_recovery = false;
    std::set<ReplayNeed> bindings;
    std::set<Binding> private_bindings;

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
            message.read_replay([this, recover](ir::Replay const* replay) {
                auto need = requirement(replay);
                if (recover)
                    private_bindings.insert(need.binding);
                bindings.insert(transfer::move(need));
            });
        }
        for (auto part = message.parts.begin(); part != message.parts.end(); ++part) {
            if (std::holds_alternative<ir::Image>(*part)) {
                image = true;
                invalid_part |= message.role != ir::Role::user;
            } else if (std::holds_alternative<ir::Reasoning>(*part))
                unbound_reasoning |= !message.replay;
            else if (!std::holds_alternative<ir::Text>(*part) &&
                     !std::holds_alternative<ir::ToolCall>(*part) &&
                     !std::holds_alternative<ir::ToolResult>(*part))
                invalid_part = true;
        }
    }
    void merge(HistoryFacts const* other) {
        incomplete |= other->incomplete;
        invalid_context |= other->invalid_context;
        scoped |= other->scoped;
        invalid_part |= other->invalid_part;
        image |= other->image;
        unbound_reasoning |= other->unbound_reasoning;
        effort |= other->effort;
        invalid_private_recovery |= other->invalid_private_recovery;
        private_recovery |= other->private_recovery;
        bindings.insert(other->bindings.begin(), other->bindings.end());
        private_bindings.insert(other->private_bindings.begin(), other->private_bindings.end());
    }
    [[nodiscard]] std::string_view issue(Policy const* policy,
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
        for (auto binding = private_bindings.cbegin(); binding != private_bindings.cend();
             ++binding)
            if (*binding != policy->target)
                return "private recovery binding mismatch";
        for (auto need = bindings.cbegin(); need != bindings.cend(); ++need) {
            if (need->binding == policy->target)
                continue;
            auto edge = policy->edge(need->binding.endpoint);
            if (edge ? !permits(&*need, edge) : !policy->accepted.contains(need->binding))
                return "history replay binding mismatch";
        }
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
        friend auto operator<=>(RouteFact, RouteFact) = default;
    };
    // Preserve the first occurrence of each distinct route/marker fact,
    // not one copy of every opaque item in settled history.
    std::vector<RouteFact> routes;
    bool valid_payload = true, invalid_payload_window = false, malformed_effort = false;
    template <class Equal> void add(ir::MessageView message, Equal equal) {
        history.add(message);
        malformed_effort |= message.malformed_effort_update();
        (void)message.read_effort(false, [this](ir::EffortUpdate const* effort) {
            efforts.insert({{effort->wire_shape, effort->endpoint_id, effort->model_id},
                            effort->route_origin,
                            effort->effort});
            return true;
        });
        if (!message.replay)
            return;
        message.read_replay([this, source = &message, equal](ir::Replay const* replay) {
            bool window = replay->payload.contains("_pal_compaction"), opaque = has_opaque(*source);
            if (!window && !opaque)
                return;
            RouteFact fact{{replay->shape.value, replay->endpoint_id, replay->model_id},
                           {},
                           window,
                           true,
                           opaque};
            if (window) {
                fact.valid_window = window_schema(replay);
                if (fact.valid_window)
                    fact.window_origin.assign(
                        text(&replay->payload.at("_pal_compaction"), "origin"));
            }
            if (opaque && window && !fact.valid_window)
                invalid_payload_window = true;
            if (std::find(routes.begin(), routes.end(), fact) == routes.end())
                routes.push_back(transfer::move(fact));
            if (opaque && valid_payload && !payload_valid(*source, equal))
                valid_payload = false;
        });
    }
    Issue effort_issue(Policy const* policy) const {
        if (malformed_effort)
            return Issue::effort_binding;
        for (auto mark = efforts.cbegin(); mark != efforts.cend(); ++mark) {
            if (!policy->updates || !policy->levels.contains(mark->level) ||
                mark->binding.shape != policy->target.shape ||
                mark->binding.model != policy->target.model ||
                (!mark->origin.empty() && mark->origin != policy->origin))
                return Issue::effort_binding;
            if (mark->binding.endpoint != policy->target.endpoint &&
                (!policy->aliases.contains(mark->binding.endpoint) ||
                 !policy->accepted.contains(mark->binding)))
                return Issue::effort_binding;
        }
        return Issue::none;
    }
    Issue route_issue(Policy const* policy) const {
        for (auto fact = routes.cbegin(); fact != routes.cend(); ++fact) {
            auto edge = policy->edge(fact->binding.endpoint);
            if (edge && edge->source == fact->binding) {
                if (fact->window) {
                    if (!fact->valid_window)
                        return Issue::window_schema;
                    if (!edge->compaction || edge->origin != fact->window_origin)
                        return Issue::window_origin;
                } else if (!edge->history || !edge->reasoning)
                    return Issue::opaque_binding;
                continue;
            }
            if (fact->window) {
                if (!fact->valid_window)
                    return Issue::window_schema;
                if (fact->window_origin != policy->origin)
                    return Issue::window_origin;
            }
            if (fact->opaque && fact->binding != policy->target &&
                !policy->accepted.contains(fact->binding))
                return Issue::opaque_binding;
        }
        return Issue::none;
    }
};
}
