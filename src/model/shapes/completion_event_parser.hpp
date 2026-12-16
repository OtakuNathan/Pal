#pragma once
#include "wire_dfa.hpp"
#include "official_wire_vocabulary.inc"
#include "selective_event.hpp"
#include "wire_identity.hpp"

namespace pal::native_v1::model::shapes::completion_wire {
using wire_dfa::Name;
using wire_dfa::NameDfa;
namespace sw = selective_wire;
enum class Root : std::uint8_t {
    id,
    model,
    tier,
    provider,
    error,
    usage,
    diagnostics,
    event_type,
    sequence,
    response,
    message,
    choices,
    count
};
enum class Choice : std::uint8_t { index, delta, message, finish, count };
enum class Delta : std::uint8_t { role, content, reasoning, refusal, tool_calls, count };
struct Traits {
    using Root = completion_wire::Root;
    using Choice = completion_wire::Choice;
    using Delta = completion_wire::Delta;
    static constexpr auto root_count = static_cast<std::size_t>(Root::count);
    static constexpr auto choice_count = static_cast<std::size_t>(Choice::count);
    static constexpr auto delta_count = static_cast<std::size_t>(Delta::count);
    static constexpr Root choices_field = Root::choices;
    static constexpr Choice delta_field = Choice::delta;
    using RootDfa =
        NameDfa<Root, Name<"id", Root::id>, Name<"model", Root::model>,
                Name<"service_tier", Root::tier>, Name<"provider", Root::provider>,
                Name<"error", Root::error>, Name<"usage", Root::usage>,
                Name<"prompt_cache_diagnostics", Root::diagnostics>, Name<"type", Root::event_type>,
                Name<"sequence_number", Root::sequence>, Name<"response", Root::response>,
                Name<"message", Root::message>, Name<"choices", Root::choices>>;
    using ChoiceDfa =
        NameDfa<Choice, Name<"index", Choice::index>, Name<"delta", Choice::delta>,
                Name<"message", Choice::message>, Name<"finish_reason", Choice::finish>>;
    using DeltaDfa =
        NameDfa<Delta, Name<"role", Delta::role>, Name<"content", Delta::content>,
                Name<"reasoning_content", Delta::reasoning>, Name<"refusal", Delta::refusal>,
                Name<"tool_calls", Delta::tool_calls>>;
    static constexpr bool retain_root(Root field) noexcept {
        return field == Root::usage || field == Root::diagnostics || field == Root::sequence ||
               field == Root::response || field == Root::message;
    }
    static constexpr bool retain_delta(Delta field) noexcept {
        return field == Delta::tool_calls;
    }
};
enum class FinishKind : std::uint8_t { length, filtered, tools, stop };
using FinishDfa = NameDfa<FinishKind, Name<"length", FinishKind::length>,
                          Name<"content_filter", FinishKind::filtered>,
                          Name<"tool_calls", FinishKind::tools>, Name<"stop", FinishKind::stop>>;
enum class TextKind : std::uint8_t { absent, null, text };
struct TextValue {
    TextKind kind = TextKind::absent;
    std::string value;
};
struct DeltaValue {
    bool assistant_role = false;
    TextValue reasoning, content, refusal;
    bool tool_calls_present = false;
    ir::Json tool_calls;
    ir::Json extras;
};
struct Event {
    bool provider_error = false, choice_present = false, evidence_final = false;
    ProviderIdentity identity;
    ir::Json usage, diagnostics, nested;
    std::optional<std::int64_t> sequence;
    std::optional<DeltaValue> delta;
    std::optional<FinishKind> finish;
};
inline ir::Result<TextValue> text_value(sw::Slot value) {
    if (value.type == sw::Type::absent)
        return TextValue{};
    if (value.type == sw::Type::null)
        return TextValue{TextKind::null, {}};
    if (value.type != sw::Type::string)
        return sw::schema("invalid completion text delta");
    return TextValue{TextKind::text, std::move(value.text)};
}
inline ir::Result<Event> parse(std::string_view input,
                               ir::JsonScanMode mode = ir::JsonScanMode::automatic) {
    auto projected = sw::parse<Traits>(input, mode);
    if (auto* error = std::get_if<ir::Error>(&projected))
        return *error;
    auto& envelope = std::get<sw::Envelope<Traits>>(projected);
    auto& root = envelope.root;
    auto& choice = envelope.choice;
    auto& delta = envelope.delta;
    Event event;
    if (root.get(Root::error).present()) {
        event.provider_error = true;
        return event;
    }
    auto identity = [&](Root field, std::string& target) -> bool {
        auto& value = root.get(field);
        if (!value.present())
            return true;
        if (value.type != sw::Type::string)
            return false;
        target = std::move(value.text);
        return true;
    };
    if (!identity(Root::id, event.identity.generation) ||
        !identity(Root::model, event.identity.model) ||
        !identity(Root::tier, event.identity.tier) ||
        !identity(Root::provider, event.identity.provider))
        return sw::schema("invalid provider identity");
    event.usage = std::move(root.get(Root::usage).retained);
    event.diagnostics = std::move(root.get(Root::diagnostics).retained);
    event.nested = std::move(
        root.get(root.get(Root::response).type != sw::Type::absent ? Root::response : Root::message)
            .retained);
    auto const& sequence = root.get(Root::sequence).retained;
    if (sequence.is_number_unsigned()) {
        auto n = sequence.get<std::uint64_t>();
        if (n <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
            event.sequence = static_cast<std::int64_t>(n);
    } else if (sequence.is_number_integer())
        event.sequence = sequence.get<std::int64_t>();
    else if (sequence.is_boolean())
        event.sequence = sequence.get<bool>() ? 1 : 0;
    auto const& type = root.get(Root::event_type);
    bool implicit_event = !type.present() || (type.type == sw::Type::string && type.text.empty());
    event.evidence_final = type.text == "response.completed" || type.text == "response.failed" ||
                           type.text == "response.incomplete" || type.text == "message_delta" ||
                           type.text == "message_stop";
    if (root.get(Root::choices).type == sw::Type::absent)
        return sw::schema("missing completion choices");
    if (root.get(Root::choices).type != sw::Type::array || envelope.choices > 1)
        return sw::schema("one completion choice required");
    if (!envelope.choices) {
        event.evidence_final |= implicit_event;
        return event;
    }
    if (!envelope.choice_object)
        return sw::schema("invalid completion choice");
    event.choice_present = true;
    auto const& index = choice.get(Choice::index);
    if (index.type != sw::Type::absent && (!index.counter || *index.counter != 0))
        return sw::schema("invalid completion choice index");
    auto const& delta_slot = choice.get(Choice::delta);
    if (delta_slot.present()) {
        if (delta_slot.type != sw::Type::object)
            return sw::schema("expected provider object");
        if (!delta.allowed(sw::mask<Delta, Delta::role, Delta::content, Delta::reasoning,
                                    Delta::refusal, Delta::tool_calls>))
            return sw::schema("unsupported provider response feature");
        DeltaValue typed;
        auto& role = delta.get(Delta::role);
        if (role.present()) {
            if (role.type != sw::Type::string || role.text != "assistant")
                return sw::schema("invalid completion role");
            typed.assistant_role = true;
        }
        auto reasoning = text_value(std::move(delta.get(Delta::reasoning)));
        if (auto* error = std::get_if<ir::Error>(&reasoning))
            return *error;
        typed.reasoning = std::get<TextValue>(std::move(reasoning));
        auto content = text_value(std::move(delta.get(Delta::content)));
        if (auto* error = std::get_if<ir::Error>(&content))
            return *error;
        typed.content = std::get<TextValue>(std::move(content));
        auto refusal = text_value(std::move(delta.get(Delta::refusal)));
        if (auto* error = std::get_if<ir::Error>(&refusal))
            return *error;
        typed.refusal = std::get<TextValue>(std::move(refusal));
        auto& calls = delta.get(Delta::tool_calls);
        typed.tool_calls_present = calls.type != sw::Type::absent;
        if (calls.present() && calls.type != sw::Type::array)
            return sw::schema("invalid completion tool deltas");
        typed.tool_calls = std::move(calls.retained);
        typed.extras = std::move(envelope.delta_extras);
        event.delta = std::move(typed);
    } else if (choice.get(Choice::message).type != sw::Type::absent)
        return sw::schema("unexpected complete message in delta stream");
    auto& finish = choice.get(Choice::finish);
    if (finish.present()) {
        if (finish.type != sw::Type::string)
            return sw::schema("missing or invalid provider text field");
        event.finish = FinishDfa::match(finish.text);
        if (!event.finish)
            return sw::schema(official_wire::CompletionFinish::match(finish.text)
                                  ? "documented completion finish is outside the admitted profile"
                                  : "unknown completion finish");
    }
    event.evidence_final |= implicit_event && bool(event.finish);
    return event;
}
}
