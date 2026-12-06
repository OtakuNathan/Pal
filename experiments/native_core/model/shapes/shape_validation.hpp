#pragma once
#include "model_failure.hpp"
#include <set>
#include <limits>
namespace pal::native_v1::model::shapes {
inline bool blank(std::string_view s) {
    return s.find_first_not_of(" \t\r\n\v\f") == s.npos;
}
// These are endpoint-policy facts supplied by the trusted registry compiler,
// not assertions from a historical envelope or HTTP content.
inline bool replay_binding_option(EndpointConfig const& config, std::string_view key,
                                  ir::Json const& value) {
    if (!value.is_array())
        return false;
    if (key == "replay_bindings") {
        for (auto const& item : value)
            if (!item.is_array() || item.size() != 3 || item[0] != config.shape.value ||
                !item[1].is_string() || !item[2].is_string() ||
                blank(item[1].get_ref<std::string const&>()) ||
                blank(item[2].get_ref<std::string const&>()))
                return false;
        return true;
    }
    if (key == "replay_aliases") {
        for (auto const& item : value)
            if (!item.is_string() || blank(item.get_ref<std::string const&>()))
                return false;
        return true;
    }
    return false;
}
inline bool replay_binding(EndpointConfig const& config, std::string_view shape,
                           std::string_view endpoint, std::string_view model) {
    if (shape != config.shape.value)
        return false;
    if (endpoint == config.endpoint_id && model == config.model_id)
        return true;
    auto accepted = config.model_options.find("replay_bindings");
    if (accepted == config.model_options.end() || !accepted->is_array())
        return false;
    for (auto const& item : *accepted)
        if (item.is_array() && item.size() == 3 && item[0] == shape && item[1] == endpoint &&
            item[2] == model)
            return true;
    return false;
}
inline bool replay_identity(ir::Replay const& replay, EndpointConfig const& config) {
    // source_payload is diagnostic only. The accepted payload still undergoes
    // the converter's structural and ordered semantic replay validation.
    return replay_binding(config, replay.shape.value, replay.endpoint_id, replay.model_id);
}
inline bool effort_binding(EndpointConfig const& config, ir::Json const& marker) {
    if (!marker.is_object() || !marker.contains("wire_shape") ||
        marker.at("wire_shape") != config.shape.value || !marker.contains("model_id") ||
        marker.at("model_id") != config.model_id || !marker.contains("endpoint_id") ||
        !marker.at("endpoint_id").is_string())
        return false;
    auto const& endpoint = marker.at("endpoint_id").get_ref<std::string const&>();
    if (endpoint == config.endpoint_id)
        return true;
    auto aliases = config.model_options.find("replay_aliases");
    if (aliases == config.model_options.end() || !aliases->is_array())
        return false;
    for (auto const& alias : *aliases)
        if (alias == endpoint)
            return replay_binding(config, config.shape.value, endpoint, config.model_id);
    return false;
}
inline Failure invalid_shape_request(std::string diagnostic) {
    auto value =
        failure(FailureKind::invalid_request, Extent::not_submitted, std::move(diagnostic));
    value.ir_error = ir::ErrorKind::schema;
    return value;
}
inline Failure invalid_shape_response(std::string diagnostic) {
    auto value = failure(FailureKind::protocol, Extent::submitted, std::move(diagnostic));
    value.ir_error = ir::ErrorKind::schema;
    return value;
}
// Root request instructions require an explicit bound endpoint policy;
// a raw IR caller cannot turn them on through request data.
inline bool root_instructions_enabled(EndpointConfig const& config) {
    auto value = config.model_options.find("instructions");
    return value != config.model_options.end() && value->is_boolean() && value->get<bool>();
}
// Shape features select the supported semantic request contract before I/O.
// Unknown policies and parts fail closed rather than becoming weaker requests.
struct SemanticFeatures {
    bool tools = false, reasoning = false, effort_updates = false, instructions = false,
         reasoning_context = false, scoped_instructions = false, vision = false;
};
inline std::optional<Failure> validate_messages(EndpointConfig const& config,
                                                ir::MessageRange messages,
                                                SemanticFeatures features) {
    auto vision_option = config.model_options.find("vision");
    bool vision =
        features.vision && vision_option != config.model_options.end() && *vision_option == true;
    for (auto const& m : messages) {
        switch (m.role) {
        case ir::Role::system:
        case ir::Role::developer:
        case ir::Role::user:
        case ir::Role::assistant:
        case ir::Role::tool:
            break;
        default:
            return invalid_shape_request("invalid message role");
        }
        bool scoped = m.instruction_scope == ir::Scope::next_user_message &&
                      features.scoped_instructions &&
                      (m.role == ir::Role::system || m.role == ir::Role::developer);
        if ((m.role == ir::Role::tool && !features.tools) || m.state != ir::State::complete ||
            (m.instruction_scope != ir::Scope::persistent && !scoped))
            return failure(FailureKind::unsupported, Extent::not_submitted,
                           "native converter message feature not yet implemented");
        // Committed item evidence is local metadata, not wire authority.
        auto fields = m.metadata.size();
        // Provider-reported terminal diagnostics are opaque satellites; they
        // never participate in request encoding or tool authorization.
        if (m.metadata.contains("provider_response_metadata")) {
            if (m.role != ir::Role::assistant ||
                !m.metadata.read_field("provider_response_metadata", false,
                                       [](ir::Json const& v) { return v.is_object(); }))
                return invalid_shape_request("invalid provider response metadata");
            --fields;
        }
        if (m.metadata.contains("continuity_part_index") && m.metadata.continuity_start())
            --fields;
        if (m.role == ir::Role::assistant && m.metadata.is_true("protocol_tool_inventory_adapted"))
            --fields;
        if (m.metadata.contains("preserve_replay_for_output_recovery")) {
            if (!config.response_hooks ||
                !m.metadata.is_true("preserve_replay_for_output_recovery") ||
                m.role != ir::Role::assistant || !m.replay ||
                !m.read_replay([&](ir::Replay const& replay) {
                    return replay.endpoint_id == config.endpoint_id &&
                           replay.model_id == config.model_id &&
                           replay.shape.value == config.shape.value;
                }) ||
                m.prompt_region == ir::Region::stable_system ||
                m.prompt_region == ir::Region::settled_history)
                return invalid_shape_request("invalid private recovery replay");
            --fields;
        }
        if (fields) {
            auto committed = m.metadata.read_field("committed_items", false,
                                                   [](ir::Json const& v) { return v.is_array(); });
            auto effort = m.metadata.read_field("pal_effort_update", false,
                                                [](ir::Json const& v) { return v.is_object(); });
            if (fields != 1 || !((m.role == ir::Role::assistant && committed) ||
                                 (features.effort_updates && m.role == ir::Role::user && effort)))
                return failure(FailureKind::unsupported, Extent::not_submitted,
                               "native converter metadata feature not yet implemented");
        }
        if (m.replay &&
            (m.role != ir::Role::assistant || !m.read_replay([&](ir::Replay const& replay) {
                return replay_identity(replay, config);
            })))
            return failure(FailureKind::unsupported, Extent::not_submitted,
                           "native converter replay lineage not supported");
        std::set<std::string_view> calls;
        for (auto const& part : m.parts) {
            if (std::holds_alternative<ir::Text>(part) && m.role != ir::Role::tool)
                continue;
            if (vision && m.role == ir::Role::user) {
                if (auto* image = std::get_if<ir::Image>(&part)) {
                    if (blank(image->source))
                        return invalid_shape_request("empty image source");
                    continue;
                }
            }
            if (features.tools && m.role == ir::Role::assistant)
                if (auto* call = std::get_if<ir::ToolCall>(&part)) {
                    if (blank(call->call_id) || blank(call->name) || !call->arguments.is_object() ||
                        !calls.insert(call->call_id).second)
                        return invalid_shape_request("invalid tool history");
                    continue;
                }
            if (features.tools && m.role == ir::Role::tool)
                if (auto* result = std::get_if<ir::ToolResult>(&part)) {
                    if (blank(result->call_id) || blank(result->name) ||
                        !calls.insert(result->call_id).second)
                        return invalid_shape_request("invalid result history");
                    continue;
                }
            if (features.reasoning && m.role == ir::Role::assistant &&
                (m.replay || (config.response_hooks &&
                              !(*config.response_hooks)->requires_reasoning_signature())) &&
                std::holds_alternative<ir::Reasoning>(part))
                continue;
            return failure(FailureKind::unsupported, Extent::not_submitted,
                           "native converter part feature not yet implemented");
        }
    }
    return {};
}
inline std::optional<Failure> validate_basic(EndpointConfig const& config,
                                             ir::RequestRef const& request,
                                             SemanticFeatures features = {}) {
    if (!request)
        return invalid_shape_request("missing model request");
    auto const& r = *request;
    auto const& p = r.policy;
    if (!r.messages || !p.max_output_tokens)
        return invalid_shape_request("invalid prompt");
    if ((!features.tools && !ir::tool_definitions(r.tools).empty()) ||
        (!features.instructions && !r.request_instructions.empty()) || !r.metadata.empty() ||
        (!features.reasoning && p.thinking_level && *p.thinking_level != ir::Thinking::off) ||
        (!features.reasoning && p.thinking_budget_tokens) ||
        (!features.reasoning_context && p.reasoning_context) ||
        p.thinking_selection != ir::ThinkingSelection::configured ||
        (p.tool_choice != "auto" && p.tool_choice != "omit" &&
         (!features.tools || (p.tool_choice != "required" && p.tool_choice != "none"))))
        return failure(FailureKind::unsupported, Extent::not_submitted,
                       "native converter feature not yet implemented");
    if (ir::tool_definitions(r.tools).empty() && p.tool_choice == "required")
        return failure(FailureKind::unsupported, Extent::not_submitted,
                       "required tool choice without definitions");
    if (r.tools && !r.tools->unique_names)
        return invalid_shape_request("invalid tool definition");
    return validate_messages(config, r.messages, features);
}
using JsonRead = lease::access::shared_access<ir::Json const>;
inline ir::Result<std::int64_t> counter_value(JsonRead input) {
    return input.read([](ir::Json const& value) -> ir::Result<std::int64_t> {
        if (value.is_number_unsigned()) {
            auto n = value.get<std::uint64_t>();
            if (n > std::uint64_t(std::numeric_limits<std::int64_t>::max()))
                return ir::Error{ir::ErrorKind::schema, "provider counter overflow"};
            return static_cast<std::int64_t>(n);
        }
        if (!value.is_number_integer() || value.get<std::int64_t>() < 0)
            return ir::Error{ir::ErrorKind::schema, "invalid provider counter"};
        return value.get<std::int64_t>();
    });
}
inline ir::Result<std::int64_t> required_counter(JsonRead input, char const* key) {
    return input.read([key](ir::Json const& object) -> ir::Result<std::int64_t> {
        if (!object.is_object())
            return ir::Error{ir::ErrorKind::schema, "expected provider object"};
        auto found = object.find(key);
        if (found == object.end())
            return ir::Error{ir::ErrorKind::schema, "missing provider counter"};
        return counter_value(lease::access::make_ro(static_cast<ir::Json const&>(*found)));
    });
}
inline std::variant<std::int64_t, Failure> counter_result(JsonRead object, char const* key) {
    auto value = required_counter(std::move(object), key);
    if (auto* error = std::get_if<ir::Error>(&value))
        return ir_protocol_failure(*error);
    return std::get<0>(value);
}
inline CountResult decode_count_value(ir::Json value, char const* field) noexcept {
    if (!value.is_object())
        return invalid_shape_response("expected provider object");
    if (auto error = value.find("error"); error != value.end() && !error->is_null())
        return provider_failure(std::move(value));
    auto count = counter_result(lease::access::make_ro(std::as_const(value)), field);
    if (auto* failed = std::get_if<Failure>(&count))
        return std::move(*failed);
    return Counted{static_cast<std::uint64_t>(std::get<std::int64_t>(count))};
}
}
