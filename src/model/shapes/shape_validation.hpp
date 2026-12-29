#pragma once
#include "../../include/pal_native/transfer.hpp"
#include "model_failure.hpp"
#include "../replay_guard.hpp"
#include <limits>
#include <set>
namespace pal::native_v1::model::shapes {
inline bool blank(std::string_view s) {
    return s.find_first_not_of(" \t\r\n\v\f") == s.npos;
}
// These are endpoint-policy facts supplied by the trusted registry compiler,
// not assertions from a historical envelope or HTTP content.
inline bool replay_binding_option(EndpointConfig const* config, std::string_view key,
                                  ir::Json const* value) {
    if (!value->is_array())
        return false;
    if (key == "replay_bindings") {
        for (auto item = (*value).cbegin(); item != (*value).cend(); ++item)
            if (!item->is_array() || item->size() != 3 || (*item)[0] != config->shape.value ||
                !(*item)[1].is_string() || !(*item)[2].is_string() ||
                blank((*item)[1].get_ref<std::string const&>()) ||
                blank((*item)[2].get_ref<std::string const&>()))
                return false;
        return true;
    }
    if (key == "replay_aliases") {
        for (auto item = (*value).cbegin(); item != (*value).cend(); ++item)
            if (!item->is_string() || blank(item->get_ref<std::string const&>()))
                return false;
        return true;
    }
    return false;
}
inline bool replay_binding(EndpointConfig const* config, std::string_view shape,
                           std::string_view endpoint, std::string_view model) {
    if (shape != config->shape.value)
        return false;
    if (endpoint == config->endpoint_id && model == config->model_id)
        return true;
    auto accepted = config->model_options.find("replay_bindings");
    if (accepted == config->model_options.end() || !accepted->is_array())
        return false;
    for (auto item = (*accepted).cbegin(); item != (*accepted).cend(); ++item)
        if (item->is_array() && item->size() == 3 && (*item)[0] == shape &&
            (*item)[1] == endpoint && (*item)[2] == model)
            return true;
    return false;
}
inline bool verified_replay(ir::Replay const* item, EndpointConfig const* config) {
    auto rows = config->model_options.find("verified_replay");
    if (rows == config->model_options.end() || config->shape.value != item->shape.value)
        return false;
    for (auto row = rows->cbegin(); row != rows->cend(); ++row) {
        if ((*row)[0] != item->endpoint_id || (*row)[1] != item->model_id)
            continue;
        auto need = replay::requirement(item);
        replay::ReplayEdge edge{need.binding, (*row)[2].get<std::string>(), (*row)[3].get<bool>(),
                                (*row)[4].get<bool>(), (*row)[5].get<bool>()};
        return replay::permits(&need, &edge);
    }
    return false;
}
inline bool replay_identity(ir::Replay const* replay, EndpointConfig const* config) {
    // source_payload is diagnostic only. The accepted payload still undergoes
    // the converter's structural and ordered semantic replay validation.
    if (auto grants = config->model_options.find("verified_replay");
        grants != config->model_options.end())
        for (auto it = grants->cbegin(); it != grants->cend(); ++it)
            if ((*it)[0] == replay->endpoint_id)
                return verified_replay(replay, config);
    return replay_binding(config, replay->shape.value, replay->endpoint_id, replay->model_id);
}
inline bool effort_binding(EndpointConfig const* config, ir::EffortUpdate const* marker) {
    if (marker->wire_shape != config->shape.value || marker->model_id != config->model_id)
        return false;
    auto const* endpoint = &marker->endpoint_id;
    if (*endpoint == config->endpoint_id)
        return true;
    auto aliases = config->model_options.find("replay_aliases");
    if (aliases == config->model_options.end() || !aliases->is_array())
        return false;
    for (auto alias = (*aliases).cbegin(); alias != (*aliases).cend(); ++alias)
        if (*alias == *endpoint)
            return replay_binding(config, config->shape.value, *endpoint, config->model_id);
    return false;
}
inline Failure invalid_shape_request(std::string diagnostic) {
    auto value =
        failure(FailureKind::invalid_request, Extent::not_submitted, transfer::move(diagnostic));
    value.ir_error.emplace(ir::ErrorKind::schema);
    return value;
}
inline Failure invalid_shape_response(std::string diagnostic) {
    auto value = failure(FailureKind::protocol, Extent::submitted, transfer::move(diagnostic));
    value.ir_error.emplace(ir::ErrorKind::schema);
    return value;
}
// Root request instructions require an explicit bound endpoint policy;
// a raw IR caller cannot turn them on through request data.
inline bool root_instructions_enabled(EndpointConfig const* config) {
    auto value = config->model_options.find("instructions");
    return value != config->model_options.end() && value->is_boolean() && value->get<bool>();
}
// Shape features select the supported semantic request contract before I/O.
// Unknown policies and parts fail closed rather than becoming weaker requests.
struct SemanticFeatures {
    bool tools = false, reasoning = false, effort_updates = false, instructions = false,
         reasoning_context = false, scoped_instructions = false, vision = false;
};
// Refusal diagnostics can reach channels as well as the journal. Describe
// the offending block structurally; never sample authored or replayed text.
inline std::string_view role_label(ir::Role role) noexcept {
    switch (role) {
    case ir::Role::system:
        return "system";
    case ir::Role::developer:
        return "developer";
    case ir::Role::user:
        return "user";
    case ir::Role::assistant:
        return "assistant";
    case ir::Role::tool:
        return "tool";
    }
    return "invalid";
}
inline std::string_view state_label(ir::State state) noexcept {
    switch (state) {
    case ir::State::in_progress:
        return "in_progress";
    case ir::State::complete:
        return "complete";
    case ir::State::incomplete:
        return "incomplete";
    }
    return "invalid";
}
inline std::string_view scope_label(ir::Scope scope) noexcept {
    switch (scope) {
    case ir::Scope::persistent:
        return "persistent";
    case ir::Scope::next_user_message:
        return "next_user_message";
    }
    return "invalid";
}
inline std::string_view region_label(ir::Region region) noexcept {
    switch (region) {
    case ir::Region::unspecified:
        return "unspecified";
    case ir::Region::stable_system:
        return "stable_system";
    case ir::Region::settled_history:
        return "settled_history";
    case ir::Region::active_input:
        return "active_input";
    case ir::Region::active_history:
        return "active_history";
    case ir::Region::active_dynamic:
        return "active_dynamic";
    }
    return "invalid";
}
inline std::string_view thinking_label(ir::Thinking value) noexcept {
    switch (value) {
    case ir::Thinking::off:
        return "off";
    case ir::Thinking::minimal:
        return "minimal";
    case ir::Thinking::low:
        return "low";
    case ir::Thinking::medium:
        return "medium";
    case ir::Thinking::high:
        return "high";
    case ir::Thinking::xhigh:
        return "xhigh";
    case ir::Thinking::max:
        return "max";
    }
    return "invalid";
}
inline std::string_view part_label(ir::Part const* part) noexcept {
    if (std::holds_alternative<ir::Text>(*part))
        return "text";
    if (std::holds_alternative<ir::Image>(*part))
        return "image";
    if (std::holds_alternative<ir::ArtifactRef>(*part))
        return "artifact";
    if (std::holds_alternative<ir::Reasoning>(*part))
        return "reasoning";
    if (std::holds_alternative<ir::ToolCall>(*part))
        return "tool_call";
    if (std::holds_alternative<ir::ToolResult>(*part))
        return "tool_result";
    return "unknown";
}
inline std::string part_shape(ir::Part const* part) {
    if (auto* text = std::get_if<ir::Text>(part))
        return " text_bytes=" + std::to_string(text->text.size());
    if (auto* image = std::get_if<ir::Image>(part))
        return " source_bytes=" + std::to_string(image->source.size());
    if (auto* call = std::get_if<ir::ToolCall>(part))
        return " arguments_type=" + std::string(call->arguments.type_name());
    if (auto* result = std::get_if<ir::ToolResult>(part))
        return " content_bytes=" + std::to_string(result->content.size());
    return {};
}
inline std::string message_site(std::size_t index, ir::Role role) {
    return "message[" + std::to_string(index) + "] role=" + std::string(role_label(role));
}
inline std::string message_site(std::size_t index, ir::MessageView const* message) {
    return message_site(index, message->role);
}
inline std::string message_shape(std::span<ir::Part const> parts) {
    return "part_count=" + std::to_string(parts.size());
}
inline std::string message_shape(ir::MessageView const* message) {
    return message_shape(message->parts);
}
inline std::string part_site(std::size_t message_index, ir::MessageView const* message,
                             std::size_t part_index) {
    auto const* part = &message->parts[part_index];
    return message_site(message_index, message) + " part[" + std::to_string(part_index) +
           "] kind=" + std::string(part_label(part)) + part_shape(part);
}
inline std::optional<Failure> validate_messages(EndpointConfig const* config,
                                                ir::MessageRange messages,
                                                SemanticFeatures features) {
    auto vision_option = config->model_options.find("vision");
    bool vision =
        features.vision && vision_option != config->model_options.end() && *vision_option == true;
    std::size_t message_index = 0;
    for (auto message : messages) {
        auto const* m = &message;
        switch (m->role) {
        case ir::Role::system:
        case ir::Role::developer:
        case ir::Role::user:
        case ir::Role::assistant:
        case ir::Role::tool:
            break;
        default:
            return invalid_shape_request("invalid message role: " +
                                         message_site(message_index, &*m) + " " + message_shape(m));
        }
        bool scoped = m->instruction_scope == ir::Scope::next_user_message &&
                      features.scoped_instructions &&
                      (m->role == ir::Role::system || m->role == ir::Role::developer);
        if (m->role == ir::Role::tool && !features.tools)
            return failure(
                FailureKind::unsupported, Extent::not_submitted,
                "native converter message feature not yet implemented: role=tool unsupported: " +
                    message_site(message_index, &*m) + " " + message_shape(m));
        if (m->state != ir::State::complete)
            return failure(FailureKind::unsupported, Extent::not_submitted,
                           "native converter message feature not yet implemented: state=" +
                               std::string(state_label(m->state)) +
                               " requires complete: " + message_site(message_index, &*m));
        if (m->instruction_scope != ir::Scope::persistent && !scoped)
            return failure(
                FailureKind::unsupported, Extent::not_submitted,
                "native converter message feature not yet implemented: instruction_scope=" +
                    std::string(scope_label(m->instruction_scope)) + ": " +
                    message_site(message_index, &*m));
        if (m->has_invalid_context_identity())
            return invalid_shape_request("invalid authored context identity: " +
                                         message_site(message_index, &*m) + " " + message_shape(m));
        // Only the typed recovery control can change the provider grammar.
        // Owner annotations are not converter admission criteria.
        if (m->recovery_replay() != ir::RecoveryReplay::none) {
            if (!config->response_hooks || m->recovery_replay() != ir::RecoveryReplay::preserve ||
                m->role != ir::Role::assistant || !m->replay ||
                !m->read_replay([config](ir::Replay const* replay) {
                    return replay->endpoint_id == config->endpoint_id &&
                           replay->model_id == config->model_id &&
                           replay->shape.value == config->shape.value;
                }) ||
                m->prompt_region == ir::Region::stable_system ||
                m->prompt_region == ir::Region::settled_history)
                return invalid_shape_request(
                    "invalid private recovery replay: " + message_site(message_index, &*m) +
                    " region=" + std::string(region_label(m->prompt_region)) + " " +
                    message_shape(m));
        }
        if (m->has_effort_update() &&
            (!features.effort_updates || m->role != ir::Role::user || m->malformed_effort_update()))
            return failure(FailureKind::unsupported, Extent::not_submitted,
                           "native converter effort update not supported: " +
                               message_site(message_index, &*m) + " " + message_shape(m));
        if (m->replay &&
            (m->role != ir::Role::assistant || !m->read_replay([config](ir::Replay const* replay) {
                return replay_identity(replay, config);
            })))
            return failure(FailureKind::unsupported, Extent::not_submitted,
                           "native converter replay lineage not supported: " +
                               message_site(message_index, &*m) + " " + message_shape(m));
        std::set<std::string_view> calls;
        for (std::size_t part_index = 0; part_index < m->parts.size(); ++part_index) {
            auto const* part = &m->parts[part_index];
            auto site = [message_index, m, part_index] {
                return part_site(message_index, m, part_index);
            };
            if (std::holds_alternative<ir::Text>(*part) && m->role != ir::Role::tool)
                continue;
            if (auto* image = std::get_if<ir::Image>(part)) {
                if (m->role != ir::Role::user)
                    return invalid_shape_request("image input requires a user message: " + site());
                if (!vision)
                    return failure(FailureKind::unsupported, Extent::not_submitted,
                                   "selected endpoint does not support image input: " + site());
                if (blank(image->source))
                    return invalid_shape_request("empty image source: " + site());
                continue;
            }
            if (features.tools && m->role == ir::Role::assistant)
                if (auto* call = std::get_if<ir::ToolCall>(part)) {
                    if (blank(call->call_id))
                        return invalid_shape_request("invalid tool history: empty call_id: " +
                                                     site());
                    if (blank(call->name))
                        return invalid_shape_request("invalid tool history: empty name: " + site());
                    if (!call->arguments.is_object())
                        return invalid_shape_request(
                            "invalid tool history: arguments is not an object: " + site());
                    if (!calls.insert(call->call_id).second)
                        return invalid_shape_request("invalid tool history: duplicate call_id: " +
                                                     site());
                    continue;
                }
            if (features.tools && m->role == ir::Role::tool)
                if (auto* result = std::get_if<ir::ToolResult>(part)) {
                    if (blank(result->call_id))
                        return invalid_shape_request("invalid result history: empty call_id: " +
                                                     site());
                    if (blank(result->name))
                        return invalid_shape_request("invalid result history: empty name: " +
                                                     site());
                    if (!calls.insert(result->call_id).second)
                        return invalid_shape_request("invalid result history: duplicate call_id: " +
                                                     site());
                    continue;
                }
            if (features.reasoning && m->role == ir::Role::assistant &&
                (m->replay || (config->response_hooks &&
                               !(*config->response_hooks)->requires_reasoning_signature())) &&
                std::holds_alternative<ir::Reasoning>(*part))
                continue;
            return failure(FailureKind::unsupported, Extent::not_submitted,
                           "native converter part feature not yet implemented: " + site());
        }
        ++message_index;
    }
    return {};
}
inline std::optional<Failure> validate_basic(EndpointConfig const* config,
                                             ir::RequestRef const request,
                                             SemanticFeatures features) {
    if (!request)
        return invalid_shape_request("missing model request");
    auto const* r = &*request.get();
    auto const* p = &r->policy;
    if (!r->messages)
        return invalid_shape_request("invalid prompt: request.messages missing");
    if (!p->max_output_tokens)
        return invalid_shape_request("invalid prompt: request.policy.max_output_tokens is unset");
    auto const tools = ir::tool_definitions(&r->tools);
    if (!features.tools && !tools.empty())
        return failure(
            FailureKind::unsupported, Extent::not_submitted,
            "native converter feature not yet implemented: request.tools unsupported (count=" +
                std::to_string(tools.size()) + ")");
    if (!features.instructions && !r->request_instructions.empty())
        return failure(
            FailureKind::unsupported, Extent::not_submitted,
            "native converter feature not yet implemented: request.request_instructions unsupported (length=" +
                std::to_string(r->request_instructions.size()) + ")");
    if (!features.reasoning && p->thinking_level && *p->thinking_level != ir::Thinking::off)
        return failure(
            FailureKind::unsupported, Extent::not_submitted,
            "native converter feature not yet implemented: request.policy.thinking_level=\"" +
                std::string(thinking_label(*p->thinking_level)) + "\" unsupported");
    if (!features.reasoning && p->thinking_budget_tokens)
        return failure(
            FailureKind::unsupported, Extent::not_submitted,
            "native converter feature not yet implemented: request.policy.thinking_budget_tokens=" +
                std::to_string(*p->thinking_budget_tokens) + " unsupported");
    if (!features.reasoning_context && p->reasoning_context)
        return failure(
            FailureKind::unsupported, Extent::not_submitted,
            "native converter feature not yet implemented: request.policy.reasoning_context unsupported");
    if (p->thinking_selection != ir::ThinkingSelection::configured)
        return failure(
            FailureKind::unsupported, Extent::not_submitted,
            "native converter feature not yet implemented: request.policy.thinking_selection unsupported");
    if (p->tool_choice != "auto" && p->tool_choice != "omit" &&
        (!features.tools || (p->tool_choice != "required" && p->tool_choice != "none")))
        return failure(
            FailureKind::unsupported, Extent::not_submitted,
            "native converter feature not yet implemented: request.policy.tool_choice unsupported (length=" +
                std::to_string(p->tool_choice.size()) + ")");
    if (tools.empty() && p->tool_choice == "required")
        return failure(
            FailureKind::unsupported, Extent::not_submitted,
            "required tool choice without definitions: request.policy.tool_choice=\"required\"");
    if (r->tools && !r->tools->unique_names)
        return invalid_shape_request(
            "invalid tool definition: request.tools contains duplicate names");
    return validate_messages(config, ir::MessageRange(r->messages), features);
}
using JsonRead = lease::access::shared_access<ir::Json const>;
inline ir::Result<std::int64_t> counter_value(JsonRead input) {

    if (input->is_number_unsigned()) {
        auto n = input->get<std::uint64_t>();
        if (n > std::uint64_t(std::numeric_limits<std::int64_t>::max()))
            return ir::Error{ir::ErrorKind::schema, "provider counter overflow"};
        return static_cast<std::int64_t>(n);
    }
    if (!input->is_number_integer() || input->get<std::int64_t>() < 0)
        return ir::Error{ir::ErrorKind::schema, "invalid provider counter"};
    return input->get<std::int64_t>();
}
inline ir::Result<std::int64_t> required_counter(JsonRead input, char const* key) {

    if (!input->is_object())
        return ir::Error{ir::ErrorKind::schema, "expected provider object"};
    auto found = input->find(key);
    if (found == input->end())
        return ir::Error{ir::ErrorKind::schema, "missing provider counter"};
    return counter_value(lease::access::make_ro(*found));
}
inline std::variant<std::int64_t, Failure> counter_result(JsonRead object, char const* key) {
    auto value = required_counter(transfer::move(object), key);
    if (std::holds_alternative<ir::Error>(value))
        return ir_protocol_failure(std::get<ir::Error>(value));
    return std::get<0>(value);
}
inline CountResult decode_count_value(ir::Json value, char const* field) noexcept {
    if (!value.is_object())
        return invalid_shape_response("expected provider object");
    if (auto error = value.find("error"); error != value.end() && !error->is_null())
        return provider_failure(transfer::move(value));
    auto count = counter_result(lease::access::make_ro(std::as_const(value)), field);
    if (std::holds_alternative<Failure>(count))
        return std::get<Failure>(transfer::move(count));
    return Counted{static_cast<std::uint64_t>(std::get<std::int64_t>(count))};
}
}
