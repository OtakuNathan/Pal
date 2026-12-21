#pragma once
#include "pal_native/prompt_ir.hpp"

namespace pal::native_v1::model::replay {
struct CompactOutputPin {
    std::shared_ptr<const ir::Json> value;
};
// Marker facts and the selected opaque prefix share immutable native lifetime.
struct CompactMarkerData {
    std::string endpoint, model;
    ir::Json fields;
    std::shared_ptr<const ir::Json> prefix;
    std::string shape = "openai_response";
};
struct CompactMarkerPin {
    std::shared_ptr<const CompactMarkerData> value;
};
// Independent semantic owners; shell fields are externally authored.
struct MessageBodyPins {
    ir::ResponseRef parts{}, replay{};
    CompactOutputPin output{};
    std::shared_ptr<const ir::Json> prefix{};
    CompactMarkerPin marker{};
};
// Positions are relative to inline R, independently of frozen L/R.
struct MessageSlot {
    std::size_t position;
    std::string message_id;
    MessageBodyPins body;
};
inline ir::Status attach_compact_payload(ir::Json& shell, ir::Json const& output,
                                         std::optional<ir::Json> prefix,
                                         CompactMarkerPin sealed = {},
                                         std::string_view endpoint = {},
                                         std::string_view model = {}) {
    if (!shell.is_object() || shell.size() != 1 || !shell.contains("_pal_compaction"))
        return ir::Error{ir::ErrorKind::schema, "invalid pinned compact seed envelope"};
    auto& marker = shell.at("_pal_compaction");
    if (sealed.value) {
        auto const& data = *sealed.value;
        if (prefix || !marker.is_object() || !marker.empty() || !data.prefix ||
            data.endpoint != endpoint || data.model != model)
            return ir::Error{ir::ErrorKind::schema, "invalid sealed compact marker slot or route"};
        marker = data.fields;
        marker["covered_prefix"] = *data.prefix;
    } else if (prefix) {
        auto slot = marker.find("covered_prefix");
        if (slot == marker.end() || !slot->is_array() || !slot->empty())
            return ir::Error{ir::ErrorKind::schema, "invalid pinned compact prefix slot"};
        *slot = std::move(*prefix);
    }
    auto full = ir::Json::object();
    full["output"] = output;
    full["_pal_compaction"] = std::move(marker);
    shell = std::move(full);
    return {};
}
inline ir::Status attach_compact_envelope(ir::Json& replay, ir::Json const& output,
                                          std::optional<ir::Json> prefix,
                                          CompactMarkerPin sealed = {}) {
    auto payload = replay.find("payload");
    if (payload == replay.end())
        return ir::Error{ir::ErrorKind::schema, "missing compact replay payload"};
    std::string_view endpoint, model;
    if (sealed.value) {
        auto ep = replay.find("endpoint_id"), id = replay.find("model_id");
        if (ep == replay.end() || !ep->is_string() || id == replay.end() || !id->is_string())
            return ir::Error{ir::ErrorKind::schema, "missing compact replay route"};
        endpoint = *ep->get_ptr<const ir::Json::string_t*>();
        model = *id->get_ptr<const ir::Json::string_t*>();
    }
    return attach_compact_payload(*payload, output, std::move(prefix), std::move(sealed), endpoint,
                                  model);
}
// Decode the small authored shell, then adopt native semantic fields in IR
// rather than emitting and parsing their JSON representations again.
inline ir::Result<ir::Message> decode_pinned_message(ir::Json shell, MessageBodyPins const& pins) {
    if ((!pins.parts && !pins.replay && !pins.output.value) ||
        ((pins.prefix || pins.marker.value) && !pins.output.value))
        return ir::Error{ir::ErrorKind::schema, "missing pinned message body"};
    auto decoded = ir::decode_message(std::move(shell));
    if (auto* error = std::get_if<ir::Error>(&decoded))
        return *error;
    auto message = std::get<ir::Message>(std::move(decoded));
    auto matches = [&](ir::ResponseRef const& owner) {
        return owner && owner->message.message_id == message.message_id &&
               owner->message.role == message.role && owner->message.state == message.state &&
               message.state == ir::State::complete;
    };
    if (pins.parts) {
        if (!matches(pins.parts) || !message.parts.empty())
            return ir::Error{ir::ErrorKind::schema, "invalid pinned message parts shell"};
        message.parts = pins.parts->message.parts;
    }
    if (pins.replay) {
        if (pins.output.value || !matches(pins.replay) || !message.replay ||
            !pins.replay->message.replay)
            return ir::Error{ir::ErrorKind::schema, "invalid pinned message replay shell"};
        auto const& original = *pins.replay->message.replay;
        auto const& replay = *message.replay;
        if (replay.shape.value != original.shape.value ||
            replay.endpoint_id != original.endpoint_id || replay.model_id != original.model_id ||
            !replay.payload.empty() ||
            bool(replay.source_payload) != bool(original.source_payload) ||
            (replay.source_payload && !replay.source_payload->empty()))
            return ir::Error{ir::ErrorKind::schema, "pinned message replay binding changed"};
        message.replay = original;
    }
    if (pins.output.value) {
        if (!message.replay || !pins.marker.value ||
            message.replay->shape.value != pins.marker.value->shape ||
            message.replay->source_payload)
            return ir::Error{ir::ErrorKind::schema, "invalid pinned compact message"};
        auto& replay = *message.replay;
        std::optional<ir::Json> prefix;
        if (pins.prefix)
            prefix = *pins.prefix;
        if (auto error =
                attach_compact_payload(replay.payload, *pins.output.value, std::move(prefix),
                                       pins.marker, replay.endpoint_id, replay.model_id))
            return *error;
    }
    return message;
}
inline ir::Result<ir::MessageBatch> decode_message_slots(ir::Json messages,
                                                         std::vector<MessageSlot> slots,
                                                         ir::MessageBatch prefix = {}) {
    if (!messages.is_array())
        return ir::Error{ir::ErrorKind::schema, "missing inline messages"};
    std::size_t next = 0;
    for (auto const& slot : slots) {
        if (slot.position < next || slot.position >= messages.size())
            return ir::Error{ir::ErrorKind::schema, "invalid pinned message position"};
        next = slot.position + 1;
    }
    if (slots.empty() && !prefix)
        return ir::decode_messages(std::move(messages));
    std::vector<ir::Message> values;
    auto count = prefix ? prefix->size() : 0;
    if (messages.size() > std::numeric_limits<std::size_t>::max() - count)
        return ir::Error{ir::ErrorKind::limit, "request right message count overflow"};
    values.reserve(count + messages.size());
    if (prefix)
        values.insert(values.end(), prefix->begin(), prefix->end());
    auto slot = slots.begin();
    for (std::size_t i = 0; i < messages.size(); ++i) {
        auto decoded = slot != slots.end() && slot->position == i
                           ? decode_pinned_message(std::move(messages[i]), slot->body)
                           : ir::decode_message(std::move(messages[i]));
        if (auto* error = std::get_if<ir::Error>(&decoded))
            return *error;
        auto message = std::get<ir::Message>(std::move(decoded));
        if (slot != slots.end() && slot->position == i) {
            if (message.message_id != slot->message_id)
                return ir::Error{ir::ErrorKind::schema, "pinned message identity changed"};
            ++slot;
        }
        values.push_back(std::move(message));
    }
    return ir::NativeValues::seal_messages(std::move(values));
}
inline ir::Result<ir::RequestRef>
decode_request_envelope(std::string_view bytes, std::vector<MessageSlot> slots,
                        ir::MessageBatch right = {}, ir::ToolBatch tools = {},
                        ir::FrozenInput input = {}, std::optional<ir::ResolvedPolicy> policy = {},
                        ir::ActiveInput active = {}) {
    auto parsed = ir::parse_json(bytes);
    if (auto* error = std::get_if<ir::Error>(&parsed))
        return *error;
    auto envelope = std::get<ir::Json>(std::move(parsed));
    if (slots.empty())
        return ir::decode_request_with_policy(std::move(envelope), std::move(right),
                                              std::move(tools), std::move(input), policy, 0,
                                              std::move(active));
    if (right && (input || active))
        return ir::Error{ir::ErrorKind::schema, "conflicting native input pins"};
    auto messages = envelope.find("messages");
    if (messages == envelope.end())
        return ir::Error{ir::ErrorKind::schema, "missing pinned messages"};
    auto decoded = decode_message_slots(std::move(*messages), std::move(slots), std::move(right));
    if (auto* error = std::get_if<ir::Error>(&decoded))
        return *error;
    *messages = ir::Json::array();
    auto batch = std::get<ir::MessageBatch>(std::move(decoded));
    if (!input && !active)
        return ir::decode_request_with_policy(std::move(envelope), std::move(batch),
                                              std::move(tools), {}, policy, 0);
    auto request = ir::decode_request_with_policy(std::move(envelope), {}, std::move(tools),
                                                  std::move(input), policy, 0, std::move(active));
    if (auto* error = std::get_if<ir::Error>(&request))
        return *error;
    auto value = *std::get<ir::RequestRef>(request);
    value.messages = std::move(batch);
    return ir::NativeValues::seal_request(std::move(value));
}
}
