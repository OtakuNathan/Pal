#pragma once
#include "../../include/pal_native/transfer.hpp"
#include "../../include/pal_native/json_write.hpp"
#include <utility>
#include "wire_dfa.hpp"
#include "official_wire_vocabulary.inc"
#include "selective_event.hpp"
#include "wire_identity.hpp"

namespace pal::native_v1::model::shapes::gemini_wire {
using wire_dfa::Literal;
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
    using RootDfa =
        NameDfa<Root, Name<Literal{"event_type"}, Root::type>, Name<Literal{"index"}, Root::index>,
                Name<Literal{"interaction"}, Root::interaction>,
                Name<Literal{"interaction_id"}, Root::interaction_id>,
                Name<Literal{"status"}, Root::status>, Name<Literal{"step"}, Root::step>,
                Name<Literal{"delta"}, Root::delta>, Name<Literal{"usage"}, Root::usage>,
                Name<Literal{"prompt_cache_diagnostics"}, Root::diagnostics>,
                Name<Literal{"sequence_number"}, Root::sequence>, Name<Literal{"id"}, Root::id>,
                Name<Literal{"model"}, Root::model>, Name<Literal{"provider"}, Root::provider>,
                Name<Literal{"service_tier"}, Root::tier>, Name<Literal{"content"}, Root::content>,
                Name<Literal{"output"}, Root::output>, Name<Literal{"choices"}, Root::choices>,
                Name<Literal{"steps"}, Root::steps>>;
    using DeltaDfa =
        NameDfa<Delta, Name<Literal{"type"}, Delta::type>, Name<Literal{"text"}, Delta::text>,
                Name<Literal{"content"}, Delta::content>,
                Name<Literal{"signature"}, Delta::signature>,
                Name<Literal{"arguments"}, Delta::arguments>,
                Name<Literal{"annotations"}, Delta::annotations>>;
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
using KindDfa = NameDfa<
    Kind, Name<Literal{"error"}, Kind::error>, Name<Literal{"interaction.created"}, Kind::created>,
    Name<Literal{"interaction.status_update"}, Kind::progress>,
    Name<Literal{"interaction.completed"}, Kind::completed>,
    Name<Literal{"step.start"}, Kind::step_start>, Name<Literal{"step.delta"}, Kind::step_delta>,
    Name<Literal{"step.stop"}, Kind::step_stop>>;
using DeltaKindDfa = NameDfa<DeltaKind, Name<Literal{"text"}, DeltaKind::text>,
                             Name<Literal{"thought_summary"}, DeltaKind::summary>,
                             Name<Literal{"thought_signature"}, DeltaKind::signature>,
                             Name<Literal{"arguments_delta"}, DeltaKind::arguments>,
                             Name<Literal{"text_annotation_delta"}, DeltaKind::annotation>>;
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
inline ir::Result<Event> parse(std::string_view input, ir::JsonScanMode mode) {
    auto projected = sw::parse<Traits>(input, mode);
    if (std::holds_alternative<ir::Error>(projected))
        return std::get<ir::Error>(transfer::move(projected));
    auto* envelope = &std::get<sw::Envelope<Traits>>(projected);
    auto* root = &envelope->root;
    auto* delta = &envelope->delta;
    auto* name = root->get(Root::type);
    if (!name->present())
        return Event{};
    if (name->type != sw::Type::string)
        return sw::schema("missing or invalid provider text field");
    auto kind = KindDfa::match(name->text);
    if (!kind)
        return sw::schema(official_wire::GeminiEvent::match(name->text)
                              ? "documented interaction event is outside the admitted profile"
                              : "unknown interaction event");
    Event event{};
    event.kind = *kind;
    event.name.assign(std::exchange(name->text, {}));
    wire_json::replace(&event.usage, std::exchange(root->get(Root::usage)->retained, {}));
    wire_json::replace(&event.diagnostics,
                       std::exchange(root->get(Root::diagnostics)->retained, {}));
    wire_json::replace(&event.sequence, std::exchange(root->get(Root::sequence)->retained, {}));
    event.terminal = *kind == Kind::completed || root->get(Root::steps)->present();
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
    event.report_payload =
        *kind == Kind::created || *kind == Kind::progress || *kind == Kind::completed;
    if (!event.report_payload)
        wire_json::replace(&event.nested,
                           std::exchange(root->get(Root::interaction)->retained, {}));
    if (*kind == Kind::progress) {
        auto* id = root->get(Root::interaction_id);
        auto* status = root->get(Root::status);
        auto* nested = root->get(Root::interaction);
        // The documented status_update is flat, unlike created/completed.
        // Retain the older nested provider extension without granting it
        // authority to contradict the documented interaction identity.
        if (id->type != sw::Type::absent || status->type != sw::Type::absent) {
            if (id->type != sw::Type::string || status->type != sw::Type::string)
                return sw::schema("invalid interaction status update");
            if (!official_wire::GeminiStatus::match(status->text))
                return sw::schema("unknown interaction status update");
            if (nested->type != sw::Type::absent)
                return sw::schema("ambiguous interaction status update");
            wire_json::replace(&event.payload, {{"id", std::exchange(id->text, {})},
                                                {"status", std::exchange(status->text, {})}});
        } else {
            if (nested->type != sw::Type::object)
                return sw::schema("missing or invalid interaction payload");
            wire_json::replace(&event.payload, std::exchange(nested->retained, {}));
        }
    } else if (*kind == Kind::created || *kind == Kind::completed) {
        if (root->get(Root::interaction)->type != sw::Type::object)
            return sw::schema("missing or invalid interaction payload");
        wire_json::replace(&event.payload,
                           std::exchange(root->get(Root::interaction)->retained, {}));
    } else if (*kind == Kind::step_start || *kind == Kind::step_delta || *kind == Kind::step_stop) {
        auto index = root->get(Root::index)->counter;
        if (!index)
            return sw::schema("missing or invalid provider counter");
        event.index = *index;
        if (*kind == Kind::step_start) {
            if (root->get(Root::step)->type != sw::Type::object)
                return sw::schema("invalid interaction step start");
            wire_json::replace(&event.payload, std::exchange(root->get(Root::step)->retained, {}));
        } else if (*kind == Kind::step_delta) {
            if (root->get(Root::delta)->type != sw::Type::object)
                return sw::schema("missing interaction delta");
            auto* subtype = delta->get(Delta::type);
            if (subtype->type != sw::Type::string)
                return sw::schema("missing or invalid provider text field");
            auto kind = DeltaKindDfa::match(subtype->text);
            if (!kind)
                return sw::schema(
                    official_wire::GeminiDelta::match(subtype->text)
                        ? "documented interaction delta is outside the admitted profile"
                        : "unknown interaction delta");
            event.delta_kind.emplace(*kind);
            auto field = *event.delta_kind == DeltaKind::text         ? Delta::text
                         : *event.delta_kind == DeltaKind::summary    ? Delta::content
                         : *event.delta_kind == DeltaKind::signature  ? Delta::signature
                         : *event.delta_kind == DeltaKind::annotation ? Delta::annotations
                                                                      : Delta::arguments;
            auto allowed =
                sw::mask<Delta, Delta::type> | (sw::Mask{1} << static_cast<unsigned>(field));
            if (!delta->allowed(allowed))
                return sw::schema("unsupported provider response feature");
            // In the official union, only text requires a value. An absent
            // optional payload is a typed no-op, not a fabricated empty value.
            if (field != Delta::text && delta->get(field)->type == sw::Type::absent) {
                event.delta_payload_present = false;
                return event;
            }
            if (field == Delta::content) {
                if (delta->get(field)->type != sw::Type::object)
                    return sw::schema("missing interaction thought summary");
                wire_json::replace(&event.payload, std::exchange(delta->get(field)->retained, {}));
            } else if (field == Delta::annotations) {
                if (delta->get(field)->type != sw::Type::array)
                    return sw::schema("invalid interaction text annotation list");
                wire_json::replace(&event.payload, std::exchange(delta->get(field)->retained, {}));
            } else {
                if (delta->get(field)->type != sw::Type::string)
                    return sw::schema("missing or invalid provider text field");
                event.text.assign(std::exchange(delta->get(field)->text, {}));
            }
        }
    }
    return event;
}
inline ir::Result<Event> parse(std::string_view input) {
    return parse(input, ir::JsonScanMode::automatic);
}
}
