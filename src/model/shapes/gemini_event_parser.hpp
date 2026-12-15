#pragma once
#include "wire_dfa.hpp"
#include "official_wire_vocabulary.inc"
#include "selective_event.hpp"
#include "wire_identity.hpp"

namespace pal::native_v1::model::shapes::gemini_wire {
using wire_dfa::Name;
using wire_dfa::NameDfa;
namespace sw = selective_wire;
enum class Root : std::uint8_t {
    type,
    index,
    interaction,
    interaction_id,
    status,
    step,
    delta,
    usage,
    diagnostics,
    sequence,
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
enum class Delta : std::uint8_t { type, text, content, signature, arguments, annotations, count };
struct Traits {
    using Root = gemini_wire::Root;
    using Delta = gemini_wire::Delta;
    static constexpr auto root_count = static_cast<std::size_t>(Root::count);
    static constexpr auto delta_count = static_cast<std::size_t>(Delta::count);
    static constexpr Root delta_field = Root::delta;
    using RootDfa = NameDfa<
        Root, Name<"event_type", Root::type>, Name<"index", Root::index>,
        Name<"interaction", Root::interaction>, Name<"interaction_id", Root::interaction_id>,
        Name<"status", Root::status>, Name<"step", Root::step>, Name<"delta", Root::delta>,
        Name<"usage", Root::usage>, Name<"prompt_cache_diagnostics", Root::diagnostics>,
        Name<"sequence_number", Root::sequence>, Name<"id", Root::id>, Name<"model", Root::model>,
        Name<"provider", Root::provider>, Name<"service_tier", Root::tier>,
        Name<"content", Root::content>, Name<"output", Root::output>,
        Name<"choices", Root::choices>, Name<"steps", Root::steps>>;
    using DeltaDfa =
        NameDfa<Delta, Name<"type", Delta::type>, Name<"text", Delta::text>,
                Name<"content", Delta::content>, Name<"signature", Delta::signature>,
                Name<"arguments", Delta::arguments>, Name<"annotations", Delta::annotations>>;
    static constexpr bool retain_root(Root field) noexcept {
        return field == Root::interaction || field == Root::step || field == Root::usage ||
               field == Root::diagnostics || field == Root::sequence;
    }
    static constexpr bool retain_delta(Delta field) noexcept {
        return field == Delta::content || field == Delta::annotations;
    }
};
enum class Kind : std::uint8_t {
    bare,
    error,
    created,
    progress,
    completed,
    step_start,
    step_delta,
    step_stop
};
enum class DeltaKind : std::uint8_t { text, summary, signature, arguments, annotation };
using KindDfa =
    NameDfa<Kind, Name<"error", Kind::error>, Name<"interaction.created", Kind::created>,
            Name<"interaction.status_update", Kind::progress>,
            Name<"interaction.completed", Kind::completed>, Name<"step.start", Kind::step_start>,
            Name<"step.delta", Kind::step_delta>, Name<"step.stop", Kind::step_stop>>;
using DeltaKindDfa =
    NameDfa<DeltaKind, Name<"text", DeltaKind::text>, Name<"thought_summary", DeltaKind::summary>,
            Name<"thought_signature", DeltaKind::signature>,
            Name<"arguments_delta", DeltaKind::arguments>,
            Name<"text_annotation_delta", DeltaKind::annotation>>;
struct Event {
    Kind kind = Kind::bare;
    std::string name;
    std::int64_t index = 0;
    ir::Json payload, usage, diagnostics, nested, sequence;
    ProviderIdentity identity;
    bool report_payload = false, terminal = false, delta_payload_present = true;
    std::optional<DeltaKind> delta_kind;
    std::string text;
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
    if (!name.present())
        return Event{};
    if (name.type != sw::Type::string)
        return sw::schema("missing or invalid provider text field");
    auto kind = KindDfa::match(name.text);
    if (!kind)
        return sw::schema(official_wire::GeminiEvent::match(name.text)
                              ? "documented interaction event is outside the admitted profile"
                              : "unknown interaction event");
    Event event{};
    event.kind = *kind;
    event.name = std::move(name.text);
    event.usage = std::move(root.get(Root::usage).retained);
    event.diagnostics = std::move(root.get(Root::diagnostics).retained);
    event.sequence = std::move(root.get(Root::sequence).retained);
    event.terminal = *kind == Kind::completed || root.get(Root::steps).present();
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
    event.report_payload =
        *kind == Kind::created || *kind == Kind::progress || *kind == Kind::completed;
    if (!event.report_payload)
        event.nested = std::move(root.get(Root::interaction).retained);
    if (*kind == Kind::progress) {
        auto& id = root.get(Root::interaction_id);
        auto& status = root.get(Root::status);
        auto& nested = root.get(Root::interaction);
        // The documented status_update is flat, unlike created/completed.
        // Retain the older nested provider extension without granting it
        // authority to contradict the documented interaction identity.
        if (id.type != sw::Type::absent || status.type != sw::Type::absent) {
            if (id.type != sw::Type::string || status.type != sw::Type::string)
                return sw::schema("invalid interaction status update");
            if (!official_wire::GeminiStatus::match(status.text))
                return sw::schema("unknown interaction status update");
            if (nested.type != sw::Type::absent)
                return sw::schema("ambiguous interaction status update");
            event.payload = {{"id", std::move(id.text)}, {"status", std::move(status.text)}};
        } else {
            if (nested.type != sw::Type::object)
                return sw::schema("missing or invalid interaction payload");
            event.payload = std::move(nested.retained);
        }
    } else if (*kind == Kind::created || *kind == Kind::completed) {
        if (root.get(Root::interaction).type != sw::Type::object)
            return sw::schema("missing or invalid interaction payload");
        event.payload = std::move(root.get(Root::interaction).retained);
    } else if (*kind == Kind::step_start || *kind == Kind::step_delta || *kind == Kind::step_stop) {
        auto index = root.get(Root::index).counter;
        if (!index)
            return sw::schema("missing or invalid provider counter");
        event.index = *index;
        if (*kind == Kind::step_start) {
            if (root.get(Root::step).type != sw::Type::object)
                return sw::schema("invalid interaction step start");
            event.payload = std::move(root.get(Root::step).retained);
        } else if (*kind == Kind::step_delta) {
            if (root.get(Root::delta).type != sw::Type::object)
                return sw::schema("missing interaction delta");
            auto& subtype = delta.get(Delta::type);
            if (subtype.type != sw::Type::string)
                return sw::schema("missing or invalid provider text field");
            event.delta_kind = DeltaKindDfa::match(subtype.text);
            if (!event.delta_kind)
                return sw::schema(
                    official_wire::GeminiDelta::match(subtype.text)
                        ? "documented interaction delta is outside the admitted profile"
                        : "unknown interaction delta");
            auto field = *event.delta_kind == DeltaKind::text         ? Delta::text
                         : *event.delta_kind == DeltaKind::summary    ? Delta::content
                         : *event.delta_kind == DeltaKind::signature  ? Delta::signature
                         : *event.delta_kind == DeltaKind::annotation ? Delta::annotations
                                                                      : Delta::arguments;
            auto allowed =
                sw::mask<Delta, Delta::type> | (sw::Mask{1} << static_cast<unsigned>(field));
            if (!delta.allowed(allowed))
                return sw::schema("unsupported provider response feature");
            // In the official union, only text requires a value. An absent
            // optional payload is a typed no-op, not a fabricated empty value.
            if (field != Delta::text && delta.get(field).type == sw::Type::absent) {
                event.delta_payload_present = false;
                return event;
            }
            if (field == Delta::content) {
                if (delta.get(field).type != sw::Type::object)
                    return sw::schema("missing interaction thought summary");
                event.payload = std::move(delta.get(field).retained);
            } else if (field == Delta::annotations) {
                if (delta.get(field).type != sw::Type::array)
                    return sw::schema("invalid interaction text annotation list");
                event.payload = std::move(delta.get(field).retained);
            } else {
                if (delta.get(field).type != sw::Type::string)
                    return sw::schema("missing or invalid provider text field");
                event.text = std::move(delta.get(field).text);
            }
        }
    }
    return event;
}
}
