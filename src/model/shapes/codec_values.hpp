#pragma once
#include <utility>
#include "../../include/pal_native/variant_access.hpp"
#include "../../include/pal_native/transfer.hpp"
#include <algorithm>
#include "semantic_draft.hpp"
#include "decoder_result.hpp"
#include <concepts>
namespace pal::native_v1::model::shapes {
inline bool semantic_terminal(Observation const* o) noexcept {
    return std::holds_alternative<Completed>(*o) || std::holds_alternative<Failure>(*o) ||
           std::holds_alternative<Cancelled>(*o) || std::holds_alternative<Counted>(*o) ||
           std::holds_alternative<CompactionProposal>(*o) ||
           std::holds_alternative<KeepaliveCompleted>(*o);
}

// Most wire events produce a single observation. Allocate the tail only
// when an event commits multiple semantic receipts, preserving their order.
struct ObservationBatchCore {
    Observation first = Activity{};
    std::vector<Observation> tail;
    ObservationBatchCore() = default;
    template <class T>
        requires std::constructible_from<Observation, T>
    explicit ObservationBatchCore(T value) : first(transfer::move(value)) {}
    void prepend_evidence(ProviderResponseEvidence evidence) {
        if (!std::holds_alternative<Activity>(first))
            tail.insert(tail.begin(), std::exchange(first, Activity{}));
        first.emplace<Activity>(Activity{{}, {}, transfer::move(evidence)});
    }
    ir::Status add_result(Observation value) {
        if (std::holds_alternative<Activity>(value))
            return {};
        if (semantic_terminal(&(tail.empty() ? first : tail.back())))
            return semantic_error("observation after semantic terminal");
        if (std::holds_alternative<Activity>(first))
            transfer::install(&first, transfer::move(value));
        else
            tail.push_back(transfer::move(value));
        return {};
    }
};

inline ir::Result<ir::Json> parse_arguments_result(std::string_view raw) {
    auto parsed = ir::parse_json(raw.empty() ? "{}" : raw);
    if (std::holds_alternative<ir::Error>(parsed))
        return std::get<ir::Error>(transfer::move(parsed));
    auto value = std::get<0>(transfer::move(parsed));
    if (!value.is_object())
        return semantic_error("tool arguments must be an object");
    return value;
}
inline ir::Result<ir::ToolCall> typed_call_result(std::string id, std::string name,
                                                  ir::Json arguments) {
    if (blank(id) || blank(name) || !arguments.is_object())
        return semantic_error("invalid tool call");
    return ir::ToolCall{transfer::move(id), transfer::move(name), transfer::move(arguments)};
}
inline bool present(ir::Json const* value, char const* key) {
    auto it = value->find(key);
    return it != value->end() && !it->is_null();
}
inline ir::Status require_fields_result(ir::Json const* v,
                                        std::initializer_list<std::string_view> supported) {
    if (!v->is_object())
        return semantic_error("expected provider object");
    for (auto it = v->begin(); it != v->end(); ++it) {
        if (std::find(supported.begin(), supported.end(), it.key()) != supported.end())
            continue;
        if (it->is_null() ||
            ((it->is_string() || it->is_array() || it->is_object()) && it->empty()))
            continue;
        return semantic_error("unsupported provider response feature");
    }
    return {};
}
inline ir::Result<std::string> item_identity_result(SemanticDraftCore const* draft,
                                                    ir::Json const* item, std::size_t index) {
    if (!item->is_object())
        return semantic_error("invalid provider item");
    if (auto found = item->find("id"); found != item->end() && !found->is_null()) {
        if (!found->is_string())
            return semantic_error("invalid provider item identity");
        auto id = found->get<std::string>();
        if (!id.empty())
            return id;
    }
    return draft->message_id() + ":" + std::to_string(index);
}
inline ir::Status event_identity_result(http::SseEvent const* frame, std::string const* type) {
    if (!frame->event.empty() && frame->event != "message" && frame->event != *type)
        return semantic_error("SSE event identity mismatch");
    return {};
}
inline ir::Result<std::string> required_text(ir::Json const* object, char const* key) {
    if (!object->is_object())
        return semantic_error("expected provider object");
    auto found = object->find(key);
    if (found == object->end() || !found->is_string())
        return semantic_error("missing or invalid provider text field");
    return found->get<std::string>();
}
inline Observation response_observation(DecodeResult<ir::ResponseRef> result, ReplayProof proof,
                                        ProviderResponseEvidence evidence = {}) {
    if (auto* error = std::get_if<DecodeIssue>(&result)) {
        auto failure = protocol_issue(error->kind, std::exchange(error->diagnostic, {}));
        return reported_failure(transfer::move(failure), transfer::move(evidence));
    }
    evidence.usage.reset(); // terminal semantic response owns the exact same usage snapshot
    return Completed{std::get<0>(transfer::move(result)), proof, transfer::move(evidence)};
}
inline ir::Result<ir::Json> decode_arguments_result(ir::Json const* wire) {
    if (wire->is_string())
        return parse_arguments_result(wire->get_ref<std::string const&>());
    if (wire->is_object())
        return *wire;
    return semantic_error("invalid tool argument representation");
}
inline std::string message_text(ir::MessageView m) {
    std::string out;
    for (auto part = m.parts.begin(); part != m.parts.end(); ++part)
        if (auto* text = std::get_if<ir::Text>(&*part))
            out += text->text;
    return out;
}
}
