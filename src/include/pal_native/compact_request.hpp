#pragma once
#include "transfer.hpp"
#include "host_pin.hpp"
#include "json_write.hpp"
#include "pal_native/prompt_ir.hpp"

namespace pal::native_v1::model::replay {
struct CompactOutputPin {
    flux_foundry::lite_ptr<const ir::Json> value;
};
// Marker facts and the selected opaque prefix share immutable native lifetime.
struct CompactMarkerData {
    std::string endpoint, model;
    ir::Json fields;
    flux_foundry::lite_ptr<const ir::Json> prefix;
    std::string shape = "openai_response";
};
struct CompactMarkerPin {
    flux_foundry::lite_ptr<const CompactMarkerData> value;
};
// Independent semantic owners; shell fields are externally authored.
struct MessageBodyPins {
    ir::ResponseRef parts{}, replay{};
    CompactOutputPin output{};
    flux_foundry::lite_ptr<const ir::Json> prefix{};
    CompactMarkerPin marker{};
};
// Positions are relative to inline R, independently of frozen L/R.
struct MessageSlot {
    std::size_t position;
    std::string message_id;
    MessageBodyPins body;
};
template <class Output>
inline ir::Status materialize_compact_payload(ir::Json* shell, Output output,
                                              std::optional<ir::Json> prefix,
                                              CompactMarkerPin sealed, std::string_view endpoint,
                                              std::string_view model) {
    if (!shell->is_object() || shell->size() != 1 || !shell->contains("_pal_compaction"))
        return ir::Error{ir::ErrorKind::schema, "invalid pinned compact seed envelope"};
    auto* marker = &shell->at("_pal_compaction");
    if (sealed.value) {
        auto data = transfer::move(sealed).value;
        if (prefix || !marker->is_object() || !marker->empty() || !data->prefix ||
            data->endpoint != endpoint || data->model != model)
            return ir::Error{ir::ErrorKind::schema, "invalid sealed compact marker slot or route"};
        wire_json::replace(marker, data->fields);
        wire_json::put(marker, "covered_prefix", *data->prefix);
    } else if (prefix) {
        auto slot = marker->find("covered_prefix");
        if (slot == marker->end() || !slot->is_array() || !slot->empty())
            return ir::Error{ir::ErrorKind::schema, "invalid pinned compact prefix slot"};
        wire_json::replace(&*slot, *transfer::move(prefix));
    }
    auto full = ir::Json::object();
    wire_json::put(&full, "output", output());
    wire_json::put(&full, "_pal_compaction", std::exchange(*marker, ir::Json{}));
    shell->swap(full);
    return {};
}
inline ir::Status attach_compact_payload(ir::Json* shell, ir::Json const* output,
                                         std::optional<ir::Json> prefix, CompactMarkerPin sealed,
                                         std::string_view endpoint, std::string_view model) {
    return materialize_compact_payload(
        shell, [output] { return *output; }, transfer::move(prefix), transfer::move(sealed),
        endpoint, model);
}
template <class Output>
inline ir::Status attach_compact_envelope(ir::Json* replay, Output output,
                                          std::optional<ir::Json> prefix, CompactMarkerPin sealed) {
    auto payload = replay->find("payload");
    if (payload == replay->end())
        return ir::Error{ir::ErrorKind::schema, "missing compact replay payload"};
    if (!sealed.value)
        return materialize_compact_payload(&*payload, transfer::move(output),
                                           transfer::move(prefix), {}, {}, {});
    auto ep = replay->find("endpoint_id"), id = replay->find("model_id");
    if (ep == replay->end() || !ep->is_string() || id == replay->end() || !id->is_string())
        return ir::Error{ir::ErrorKind::schema, "missing compact replay route"};
    return materialize_compact_payload(
        &*payload, transfer::move(output), transfer::move(prefix), transfer::move(sealed),
        *ep->get_ptr<const ir::Json::string_t*>(), *id->get_ptr<const ir::Json::string_t*>());
}
// Decode the small authored shell, then adopt native semantic fields in IR
// rather than emitting and parsing their JSON representations again.
inline ir::Result<ir::Message> decode_pinned_message(ir::Json shell, MessageBodyPins pins) {
    if ((!pins.parts && !pins.replay && !pins.output.value) ||
        ((pins.prefix || pins.marker.value) && !pins.output.value))
        return ir::Error{ir::ErrorKind::schema, "missing pinned message body"};
    auto decoded = ir::decode_message(transfer::move(shell));
    if (std::holds_alternative<ir::Error>(decoded))
        return std::get<ir::Error>(transfer::move(decoded));
    auto message = std::get<ir::Message>(transfer::move(decoded));
    auto matches = [expected = &message](ir::ResponseRef const* ref) {
        return *ref && (*ref)->message.message_id == expected->message_id &&
               (*ref)->message.role == expected->role && (*ref)->message.state == expected->state &&
               expected->state == ir::State::complete;
    };
    if (pins.parts) {
        if (!matches(&pins.parts) || !message.parts.empty())
            return ir::Error{ir::ErrorKind::schema, "invalid pinned message parts shell"};
        message.parts.assign(pins.parts->message.parts.begin(), pins.parts->message.parts.end());
    }
    if (pins.replay) {
        if (pins.output.value || !matches(&pins.replay) || !message.replay ||
            !pins.replay->message.replay)
            return ir::Error{ir::ErrorKind::schema, "invalid pinned message replay shell"};
        auto const* original = &*pins.replay->message.replay;
        auto const* replay = &*message.replay;
        if (replay->shape.value != original->shape.value ||
            replay->endpoint_id != original->endpoint_id ||
            replay->model_id != original->model_id || !replay->payload.empty() ||
            bool(replay->source_payload) != bool(original->source_payload) ||
            (replay->source_payload && !replay->source_payload->empty()))
            return ir::Error{ir::ErrorKind::schema, "pinned message replay binding changed"};
        message.replay.emplace(*original);
    }
    if (pins.output.value) {
        if (!message.replay || !pins.marker.value ||
            message.replay->shape.value != pins.marker.value->shape ||
            message.replay->source_payload)
            return ir::Error{ir::ErrorKind::schema, "invalid pinned compact message"};
        auto* replay = &*message.replay;
        std::optional<ir::Json> prefix;
        if (pins.prefix)
            prefix.emplace(*pins.prefix);
        if (auto error = attach_compact_payload(&replay->payload, pins.output.value.get(),
                                                transfer::move(prefix), pins.marker,
                                                replay->endpoint_id, replay->model_id))
            return *error;
    }
    return message;
}
inline ir::Result<ir::MessageBatch>
decode_message_slots(ir::Json messages, std::vector<MessageSlot> slots, ir::MessageBatch prefix) {
    if (!messages.is_array())
        return ir::Error{ir::ErrorKind::schema, "missing inline messages"};
    std::size_t next = 0;
    for (auto slot = slots.begin(); slot != slots.end(); ++slot) {
        if (slot->position < next || slot->position >= messages.size())
            return ir::Error{ir::ErrorKind::schema, "invalid pinned message position"};
        next = slot->position + 1;
    }
    if (slots.empty() && !prefix)
        return ir::decode_messages(transfer::move(messages));
    std::vector<ir::Message> values;
    auto count = prefix ? prefix->size() : 0;
    if (messages.size() > std::numeric_limits<std::size_t>::max() - count)
        return ir::Error{ir::ErrorKind::limit, "request right message count overflow"};
    values.reserve(count + messages.size());
    if (prefix)
        values.insert(values.end(), prefix->begin(), prefix->end());
    std::size_t slot = 0;
    for (std::size_t i = 0; i < messages.size(); ++i) {
        auto decoded = slot < slots.size() && slots[slot].position == i
                           ? decode_pinned_message(std::exchange(messages[i], ir::Json{}),
                                                   std::exchange(slots[slot].body, {}))
                           : ir::decode_message(std::exchange(messages[i], ir::Json{}));
        if (std::holds_alternative<ir::Error>(decoded))
            return std::get<ir::Error>(transfer::move(decoded));
        auto message = std::get<ir::Message>(transfer::move(decoded));
        if (slot < slots.size() && slots[slot].position == i) {
            if (message.message_id != slots[slot].message_id)
                return ir::Error{ir::ErrorKind::schema, "pinned message identity changed"};
            ++slot;
        }
        values.push_back(transfer::move(message));
    }
    return ir::NativeValues::seal_messages(transfer::move(values));
}
inline ir::Result<ir::MessageBatch> decode_message_slots(ir::Json messages,
                                                         std::vector<MessageSlot> slots) {
    return decode_message_slots(transfer::move(messages), transfer::move(slots), {});
}
inline ir::Result<ir::RequestRef>
decode_request_envelope(std::string_view bytes, std::vector<MessageSlot> slots,
                        ir::MessageBatch right, ir::ToolBatch tools, ir::FrozenInput input,
                        std::optional<ir::ResolvedPolicy> policy, ir::ActiveInput active) {
    auto parsed = ir::parse_json(bytes);
    if (std::holds_alternative<ir::Error>(parsed))
        return std::get<ir::Error>(transfer::move(parsed));
    auto envelope = std::get<ir::Json>(transfer::move(parsed));
    if (slots.empty())
        return ir::decode_request_with_policy(transfer::move(envelope), transfer::move(right),
                                              transfer::move(tools), transfer::move(input), policy,
                                              0, transfer::move(active));
    if (right && (input || active))
        return ir::Error{ir::ErrorKind::schema, "conflicting native input pins"};
    auto messages = envelope.find("messages");
    if (messages == envelope.end())
        return ir::Error{ir::ErrorKind::schema, "missing pinned messages"};
    auto decoded = decode_message_slots(std::exchange(*messages, ir::Json::array()),
                                        transfer::move(slots), transfer::move(right));
    if (std::holds_alternative<ir::Error>(decoded))
        return std::get<ir::Error>(transfer::move(decoded));

    auto batch = std::get<ir::MessageBatch>(transfer::move(decoded));
    return ir::decode_request_with_tail(transfer::move(envelope), transfer::move(batch),
                                        transfer::move(tools), transfer::move(input), policy,
                                        transfer::move(active));
}
}
