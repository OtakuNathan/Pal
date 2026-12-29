#pragma once
#include "../../include/pal_native/transfer.hpp"
#include "../../include/pal_native/json_write.hpp"
#include <utility>
#include "wire_dfa.hpp"
#include "official_wire_vocabulary.inc"
#include "selective_event.hpp"
#include "wire_identity.hpp"

namespace pal::native_v1::model::shapes::anthropic_wire {
using wire_dfa::Literal;
using wire_dfa::Name;
using wire_dfa::NameDfa;
namespace sw = selective_wire;
enum class Root : std::uint8_t {
    type,
    error,
    index,
    message,
    block,
    delta,
    usage,
    diagnostics,
    sequence,
    response,
    id,
    model,
    provider,
    tier,
    content,
    output,
    choices,
    steps,
    count
};
enum class Delta : std::uint8_t {
    type,
    text,
    thinking,
    signature,
    partial_json,
    citation,
    stop_reason,
    stop_sequence,
    stop_details,
    container,
    count
};
struct Traits {
    using Root = anthropic_wire::Root;
    using Delta = anthropic_wire::Delta;
    static constexpr auto root_count = static_cast<std::size_t>(Root::count);
    static constexpr auto delta_count = static_cast<std::size_t>(Delta::count);
    static constexpr Root delta_field = Root::delta;
    using RootDfa =
        NameDfa<Root, Name<Literal{"type"}, Root::type>, Name<Literal{"error"}, Root::error>,
                Name<Literal{"index"}, Root::index>, Name<Literal{"message"}, Root::message>,
                Name<Literal{"content_block"}, Root::block>, Name<Literal{"delta"}, Root::delta>,
                Name<Literal{"usage"}, Root::usage>,
                Name<Literal{"prompt_cache_diagnostics"}, Root::diagnostics>,
                Name<Literal{"sequence_number"}, Root::sequence>,
                Name<Literal{"response"}, Root::response>, Name<Literal{"id"}, Root::id>,
                Name<Literal{"model"}, Root::model>, Name<Literal{"provider"}, Root::provider>,
                Name<Literal{"service_tier"}, Root::tier>, Name<Literal{"content"}, Root::content>,
                Name<Literal{"output"}, Root::output>, Name<Literal{"choices"}, Root::choices>,
                Name<Literal{"steps"}, Root::steps>>;
    using DeltaDfa =
        NameDfa<Delta, Name<Literal{"type"}, Delta::type>, Name<Literal{"text"}, Delta::text>,
                Name<Literal{"thinking"}, Delta::thinking>,
                Name<Literal{"signature"}, Delta::signature>,
                Name<Literal{"partial_json"}, Delta::partial_json>,
                Name<Literal{"citation"}, Delta::citation>,
                Name<Literal{"stop_reason"}, Delta::stop_reason>,
                Name<Literal{"stop_sequence"}, Delta::stop_sequence>,
                Name<Literal{"stop_details"}, Delta::stop_details>,
                Name<Literal{"container"}, Delta::container>>;
    static constexpr bool retain_root(Root field) noexcept {
        return field == Root::message || field == Root::block || field == Root::usage ||
               field == Root::diagnostics || field == Root::sequence || field == Root::response;
    }
    static constexpr bool retain_delta(Delta field) noexcept {
        return field == Delta::citation || field == Delta::stop_details ||
               field == Delta::container;
    }
};
enum class Kind : std::uint8_t {
    error,
    ping,
    message_start,
    block_start,
    block_delta,
    block_stop,
    message_delta,
    message_stop,
    unknown_activity
};
enum class DeltaKind : std::uint8_t { text, thinking, signature, input_json, citation };
using KindDfa =
    NameDfa<Kind, Name<Literal{"error"}, Kind::error>, Name<Literal{"ping"}, Kind::ping>,
            Name<Literal{"message_start"}, Kind::message_start>,
            Name<Literal{"content_block_start"}, Kind::block_start>,
            Name<Literal{"content_block_delta"}, Kind::block_delta>,
            Name<Literal{"content_block_stop"}, Kind::block_stop>,
            Name<Literal{"message_delta"}, Kind::message_delta>,
            Name<Literal{"message_stop"}, Kind::message_stop>>;
using DeltaKindDfa = NameDfa<DeltaKind, Name<Literal{"text_delta"}, DeltaKind::text>,
                             Name<Literal{"thinking_delta"}, DeltaKind::thinking>,
                             Name<Literal{"signature_delta"}, DeltaKind::signature>,
                             Name<Literal{"input_json_delta"}, DeltaKind::input_json>,
                             Name<Literal{"citations_delta"}, DeltaKind::citation>>;
struct Event {
    Kind kind;
    std::string name;
    std::int64_t index = 0;
    ir::Json payload, usage, diagnostics, nested, citation, stop_details, container;
    // message_start already owns its nested message; use that value for
    // reporting unless the provider supplies a response object instead.
    bool report_payload = false;
    ProviderIdentity identity;
    std::optional<std::int64_t> sequence;
    std::optional<DeltaKind> delta_kind;
    std::string text;
    std::optional<std::string> stop_reason, stop_sequence;
};
inline ir::Result<Event> parse(std::string_view input, ir::JsonScanMode mode) {
    auto projected = sw::parse<Traits>(input, mode);
    if (std::holds_alternative<ir::Error>(projected))
        return std::get<ir::Error>(transfer::move(projected));
    auto* envelope = &std::get<sw::Envelope<Traits>>(projected);
    auto* root = &envelope->root;
    auto* delta = &envelope->delta;
    auto* name = root->get(Root::type);
    if (name->type != sw::Type::string)
        return sw::schema("missing or invalid provider text field");
    auto kind = KindDfa::match(name->text);
    if (!kind) {
        if (official_wire::AnthropicEvent::match(name->text) ||
            official_wire::AnthropicBetaEvent::match(name->text))
            return sw::schema("documented messages event is outside the admitted profile");
        // The SDK explicitly allows unknown advisory events. Only a proven
        // nonsemantic envelope may pass; no invented usage or tool authority.
        constexpr auto allowed =
            sw::mask<Root, Root::type, Root::usage, Root::sequence, Root::diagnostics>;
        if (name->text.empty() || name->text.starts_with("content_block_") ||
            name->text.starts_with("message_") || name->text.starts_with("error") ||
            name->text.starts_with("ping") || (root->seen & ~allowed) || root->unknown_nonempty)
            return sw::schema("unknown messages semantic event");
        Event future{};
        future.kind = Kind::unknown_activity;
        future.name.assign(std::exchange(name->text, {}));
        return future;
    }
    Event event{};
    event.kind = *kind;
    event.name.assign(std::exchange(name->text, {}));
    wire_json::replace(&event.usage, std::exchange(root->get(Root::usage)->retained, {}));
    wire_json::replace(&event.diagnostics,
                       std::exchange(root->get(Root::diagnostics)->retained, {}));
    auto const* sequence = &root->get(Root::sequence)->retained;
    if (sequence->is_number_unsigned()) {
        auto value = sequence->get<std::uint64_t>();
        if (value <= std::uint64_t(std::numeric_limits<std::int64_t>::max()))
            event.sequence.emplace(static_cast<std::int64_t>(value));
    } else if (sequence->is_number_integer())
        event.sequence.emplace(sequence->get<std::int64_t>());
    else if (sequence->is_boolean())
        event.sequence.emplace(sequence->get<bool>() ? 1 : 0);
    if (root->get(Root::response)->type != sw::Type::absent)
        wire_json::replace(&event.nested, std::exchange(root->get(Root::response)->retained, {}));
    else if (*kind == Kind::message_start)
        event.report_payload = true;
    else
        wire_json::replace(&event.nested, std::exchange(root->get(Root::message)->retained, {}));
    if (root->seen & sw::mask<Root, Root::content, Root::output, Root::choices, Root::steps>) {
        auto read = [root](Root field, std::string* target) {
            auto* slot = root->get(field);
            if (slot->type == sw::Type::string)
                target->assign(std::exchange(slot->text, {}));
        };
        read(Root::id, &event.identity.generation);
        read(Root::model, &event.identity.model);
        read(Root::provider, &event.identity.provider);
        read(Root::tier, &event.identity.tier);
    }
    if (*kind == Kind::message_start) {
        if (root->get(Root::message)->type != sw::Type::object)
            return sw::schema("invalid message start");
        wire_json::replace(&event.payload, std::exchange(root->get(Root::message)->retained, {}));
    } else if (*kind == Kind::block_start || *kind == Kind::block_delta ||
               *kind == Kind::block_stop) {
        auto index = root->get(Root::index)->counter;
        if (!index)
            return sw::schema("missing or invalid provider counter");
        event.index = *index;
        if (*kind == Kind::block_start) {
            if (root->get(Root::block)->type != sw::Type::object)
                return sw::schema("invalid block start");
            wire_json::replace(&event.payload, std::exchange(root->get(Root::block)->retained, {}));
        } else if (*kind == Kind::block_delta) {
            if (root->get(Root::delta)->type != sw::Type::object)
                return sw::schema("missing block delta");
            auto* subtype = delta->get(Delta::type);
            if (subtype->type != sw::Type::string)
                return sw::schema("missing or invalid provider text field");
            auto kind = DeltaKindDfa::match(subtype->text);
            if (!kind)
                return sw::schema((official_wire::AnthropicDelta::match(subtype->text) ||
                                   official_wire::AnthropicBetaDelta::match(subtype->text))
                                      ? "documented messages delta is outside the admitted profile"
                                      : "unknown messages delta");
            event.delta_kind.emplace(*kind);
            auto field = *event.delta_kind == DeltaKind::text        ? Delta::text
                         : *event.delta_kind == DeltaKind::thinking  ? Delta::thinking
                         : *event.delta_kind == DeltaKind::signature ? Delta::signature
                         : *event.delta_kind == DeltaKind::citation  ? Delta::citation
                                                                     : Delta::partial_json;
            auto allowed =
                sw::mask<Delta, Delta::type> | (sw::Mask{1} << static_cast<unsigned>(field));
            if (!delta->allowed(allowed))
                return sw::schema("unsupported provider response feature");
            if (field == Delta::citation) {
                if (delta->get(field)->type != sw::Type::object)
                    return sw::schema("missing messages citation object");
                wire_json::replace(&event.citation, std::exchange(delta->get(field)->retained, {}));
            } else {
                if (delta->get(field)->type != sw::Type::string)
                    return sw::schema("missing or invalid provider text field");
                event.text.assign(std::exchange(delta->get(field)->text, {}));
            }
        }
    } else if (*kind == Kind::message_delta) {
        if (root->get(Root::delta)->type != sw::Type::object)
            return sw::schema("message delta before block stop");
        if (!delta->allowed(sw::mask<Delta, Delta::stop_reason, Delta::stop_sequence,
                                     Delta::stop_details, Delta::container>))
            return sw::schema("unsupported provider response feature");
        for (auto field : {Delta::stop_details, Delta::container}) {
            auto* slot = delta->get(field);
            if (slot->present() && slot->type != sw::Type::object)
                return sw::schema("invalid messages terminal metadata");
            if (field == Delta::stop_details)
                wire_json::replace(&event.stop_details, std::exchange(slot->retained, {}));
            else
                wire_json::replace(&event.container, std::exchange(slot->retained, {}));
        }
        auto* stop_sequence = delta->get(Delta::stop_sequence);
        if (stop_sequence->present()) {
            if (stop_sequence->type != sw::Type::string)
                return sw::schema("invalid messages stop sequence");
            event.stop_sequence.emplace(std::exchange(stop_sequence->text, {}));
        }
        auto* stop = delta->get(Delta::stop_reason);
        if (stop->present()) {
            if (stop->type != sw::Type::string)
                return sw::schema("missing or invalid provider text field");
            event.stop_reason.emplace(std::exchange(stop->text, {}));
        }
    }
    return event;
}
inline ir::Result<Event> parse(std::string_view input) {
    return parse(input, ir::JsonScanMode::automatic);
}
}
