#pragma once
#include "wire_dfa.hpp"
#include "official_wire_vocabulary.inc"
#include "selective_event.hpp"
#include "wire_identity.hpp"

namespace pal::native_v1::model::shapes::anthropic_wire {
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
        NameDfa<Root, Name<"type", Root::type>, Name<"error", Root::error>,
                Name<"index", Root::index>, Name<"message", Root::message>,
                Name<"content_block", Root::block>, Name<"delta", Root::delta>,
                Name<"usage", Root::usage>, Name<"prompt_cache_diagnostics", Root::diagnostics>,
                Name<"sequence_number", Root::sequence>, Name<"response", Root::response>,
                Name<"id", Root::id>, Name<"model", Root::model>, Name<"provider", Root::provider>,
                Name<"service_tier", Root::tier>, Name<"content", Root::content>,
                Name<"output", Root::output>, Name<"choices", Root::choices>,
                Name<"steps", Root::steps>>;
    using DeltaDfa =
        NameDfa<Delta, Name<"type", Delta::type>, Name<"text", Delta::text>,
                Name<"thinking", Delta::thinking>, Name<"signature", Delta::signature>,
                Name<"partial_json", Delta::partial_json>, Name<"citation", Delta::citation>,
                Name<"stop_reason", Delta::stop_reason>,
                Name<"stop_sequence", Delta::stop_sequence>,
                Name<"stop_details", Delta::stop_details>, Name<"container", Delta::container>>;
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
using KindDfa = NameDfa<
    Kind, Name<"error", Kind::error>, Name<"ping", Kind::ping>,
    Name<"message_start", Kind::message_start>, Name<"content_block_start", Kind::block_start>,
    Name<"content_block_delta", Kind::block_delta>, Name<"content_block_stop", Kind::block_stop>,
    Name<"message_delta", Kind::message_delta>, Name<"message_stop", Kind::message_stop>>;
using DeltaKindDfa = NameDfa<
    DeltaKind, Name<"text_delta", DeltaKind::text>, Name<"thinking_delta", DeltaKind::thinking>,
    Name<"signature_delta", DeltaKind::signature>, Name<"input_json_delta", DeltaKind::input_json>,
    Name<"citations_delta", DeltaKind::citation>>;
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
inline ir::Result<Event> parse(std::string_view input,
                               ir::JsonScanMode mode = ir::JsonScanMode::automatic) {
    auto projected = sw::parse<Traits>(input, mode);
    if (auto* e = std::get_if<ir::Error>(&projected))
        return *e;
    auto& envelope = std::get<sw::Envelope<Traits>>(projected);
    auto& root = envelope.root;
    auto& delta = envelope.delta;
    auto& name = root.get(Root::type);
    if (name.type != sw::Type::string)
        return sw::schema("missing or invalid provider text field");
    auto kind = KindDfa::match(name.text);
    if (!kind) {
        if (official_wire::AnthropicEvent::match(name.text) ||
            official_wire::AnthropicBetaEvent::match(name.text))
            return sw::schema("documented messages event is outside the admitted profile");
        // The SDK explicitly allows unknown advisory events. Only a proven
        // nonsemantic envelope may pass; no invented usage or tool authority.
        constexpr auto allowed =
            sw::mask<Root, Root::type, Root::usage, Root::sequence, Root::diagnostics>;
        if (name.text.empty() || name.text.starts_with("content_block_") ||
            name.text.starts_with("message_") || name.text.starts_with("error") ||
            name.text.starts_with("ping") || (root.seen & ~allowed) || root.unknown_nonempty)
            return sw::schema("unknown messages semantic event");
        Event future{};
        future.kind = Kind::unknown_activity;
        future.name = std::move(name.text);
        return future;
    }
    Event event{};
    event.kind = *kind;
    event.name = std::move(name.text);
    event.usage = std::move(root.get(Root::usage).retained);
    event.diagnostics = std::move(root.get(Root::diagnostics).retained);
    auto const& sequence = root.get(Root::sequence).retained;
    if (sequence.is_number_unsigned()) {
        auto value = sequence.get<std::uint64_t>();
        if (value <= std::uint64_t(std::numeric_limits<std::int64_t>::max()))
            event.sequence = static_cast<std::int64_t>(value);
    } else if (sequence.is_number_integer())
        event.sequence = sequence.get<std::int64_t>();
    else if (sequence.is_boolean())
        event.sequence = sequence.get<bool>() ? 1 : 0;
    if (root.get(Root::response).type != sw::Type::absent)
        event.nested = std::move(root.get(Root::response).retained);
    else if (*kind == Kind::message_start)
        event.report_payload = true;
    else
        event.nested = std::move(root.get(Root::message).retained);
    if (root.seen & sw::mask<Root, Root::content, Root::output, Root::choices, Root::steps>) {
        auto read = [&](Root field, std::string& target) {
            auto& slot = root.get(field);
            if (slot.type == sw::Type::string)
                target = std::move(slot.text);
        };
        read(Root::id, event.identity.generation);
        read(Root::model, event.identity.model);
        read(Root::provider, event.identity.provider);
        read(Root::tier, event.identity.tier);
    }
    if (*kind == Kind::message_start) {
        if (root.get(Root::message).type != sw::Type::object)
            return sw::schema("invalid message start");
        event.payload = std::move(root.get(Root::message).retained);
    } else if (*kind == Kind::block_start || *kind == Kind::block_delta ||
               *kind == Kind::block_stop) {
        auto index = root.get(Root::index).counter;
        if (!index)
            return sw::schema("missing or invalid provider counter");
        event.index = *index;
        if (*kind == Kind::block_start) {
            if (root.get(Root::block).type != sw::Type::object)
                return sw::schema("invalid block start");
            event.payload = std::move(root.get(Root::block).retained);
        } else if (*kind == Kind::block_delta) {
            if (root.get(Root::delta).type != sw::Type::object)
                return sw::schema("missing block delta");
            auto& subtype = delta.get(Delta::type);
            if (subtype.type != sw::Type::string)
                return sw::schema("missing or invalid provider text field");
            event.delta_kind = DeltaKindDfa::match(subtype.text);
            if (!event.delta_kind)
                return sw::schema((official_wire::AnthropicDelta::match(subtype.text) ||
                                   official_wire::AnthropicBetaDelta::match(subtype.text))
                                      ? "documented messages delta is outside the admitted profile"
                                      : "unknown messages delta");
            auto field = *event.delta_kind == DeltaKind::text        ? Delta::text
                         : *event.delta_kind == DeltaKind::thinking  ? Delta::thinking
                         : *event.delta_kind == DeltaKind::signature ? Delta::signature
                         : *event.delta_kind == DeltaKind::citation  ? Delta::citation
                                                                     : Delta::partial_json;
            auto allowed =
                sw::mask<Delta, Delta::type> | (sw::Mask{1} << static_cast<unsigned>(field));
            if (!delta.allowed(allowed))
                return sw::schema("unsupported provider response feature");
            if (field == Delta::citation) {
                if (delta.get(field).type != sw::Type::object)
                    return sw::schema("missing messages citation object");
                event.citation = std::move(delta.get(field).retained);
            } else {
                if (delta.get(field).type != sw::Type::string)
                    return sw::schema("missing or invalid provider text field");
                event.text = std::move(delta.get(field).text);
            }
        }
    } else if (*kind == Kind::message_delta) {
        if (root.get(Root::delta).type != sw::Type::object)
            return sw::schema("message delta before block stop");
        if (!delta.allowed(sw::mask<Delta, Delta::stop_reason, Delta::stop_sequence,
                                    Delta::stop_details, Delta::container>))
            return sw::schema("unsupported provider response feature");
        for (auto field : {Delta::stop_details, Delta::container}) {
            auto& slot = delta.get(field);
            if (slot.present() && slot.type != sw::Type::object)
                return sw::schema("invalid messages terminal metadata");
            if (field == Delta::stop_details)
                event.stop_details = std::move(slot.retained);
            else
                event.container = std::move(slot.retained);
        }
        auto& stop_sequence = delta.get(Delta::stop_sequence);
        if (stop_sequence.present()) {
            if (stop_sequence.type != sw::Type::string)
                return sw::schema("invalid messages stop sequence");
            event.stop_sequence = std::move(stop_sequence.text);
        }
        auto& stop = delta.get(Delta::stop_reason);
        if (stop.present()) {
            if (stop.type != sw::Type::string)
                return sw::schema("missing or invalid provider text field");
            event.stop_reason = std::move(stop.text);
        }
    }
    return event;
}
}
