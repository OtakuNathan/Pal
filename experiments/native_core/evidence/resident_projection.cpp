// Comparable resident projection: the per-Mark v1 mapping declared in
// pal_native/resident.hpp. The projection copies only typed observations, so a
// producer's diagnostic prose, ticket or later event can never become a status.

#include "evidence_format.hpp"
#include "pal_native/resident.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <type_traits>
#include <variant>

namespace pal::native_v1 {
namespace {

using evidence_v1::admission_name;
using evidence_v1::close_point_name;
using evidence_v1::enqueue_name;
using evidence_v1::exit_kind_name;
using evidence_v1::extent_name;
using evidence_v1::fault_kind_name;
using evidence_v1::mark_name;
using evidence_v1::memory_name;
using evidence_v1::operation_name;
using evidence_v1::phase_name;
using evidence_v1::reduction_name;
using evidence_v1::turn_kind_name;

void append_quoted(std::string& out, std::string_view text) {
    out.push_back('"');
    for (char const raw : text) {
        auto const byte = static_cast<unsigned char>(raw);
        switch (raw) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (byte < 0x20U) {
                constexpr char kHex[] = "0123456789abcdef";
                out += "\\u00";
                out.push_back(kHex[byte >> 4U]);
                out.push_back(kHex[byte & 0x0FU]);
            } else {
                out.push_back(raw);
            }
        }
    }
    out.push_back('"');
}

void append_count(std::string& out, std::uint64_t value) { out += std::to_string(value); }

void append_optional_quoted(std::string& out, std::optional<std::string> const& value) {
    if (value.has_value()) {
        append_quoted(out, *value);
    } else {
        out += "null";
    }
}

void append_optional_count(std::string& out, std::optional<std::uint64_t> const& value) {
    if (value.has_value()) {
        append_count(out, *value);
    } else {
        out += "null";
    }
}

// Turn and generation follow the subject lease (or ticket owner); effect kind and
// sequence exist only for a ticketed effect. A presented identity is the same
// projection when it is a lease or a ticket.
struct SubjectFields {
    std::optional<std::string> turn;
    std::optional<std::uint64_t> generation;
    std::optional<std::string> effect_kind;
    std::optional<std::uint64_t> effect_sequence;
};

SubjectFields subject_fields(std::monostate const&) { return {}; }

SubjectFields subject_fields(Lease const& lease) {
    return SubjectFields{lease.turn_id, lease.generation, std::nullopt, std::nullopt};
}

SubjectFields subject_fields(TraceEffect const& effect) {
    return SubjectFields{effect.ticket.owner.turn_id, effect.ticket.owner.generation,
                         std::string(operation_name(effect.op)), effect.ticket.sequence};
}

SubjectFields subject_fields(TraceIdentity const& identity) {
    return std::visit([](auto const& value) { return subject_fields(value); }, identity);
}

// identity(x): null, a lease, or a ticket, in the declared field order.
std::string identity_text(TraceIdentity const& identity) {
    return std::visit(
        [](auto const& value) -> std::string {
            using Value = std::decay_t<decltype(value)>;
            std::string out = "[";
            if constexpr (std::is_same_v<Value, std::monostate>) {
                return "null";
            } else if constexpr (std::is_same_v<Value, Lease>) {
                append_quoted(out, value.turn_id);
                out.push_back(',');
                append_quoted(out, turn_kind_name(value.kind));
                out.push_back(',');
                append_count(out, value.generation);
            } else {
                append_quoted(out, value.ticket.owner.turn_id);
                out.push_back(',');
                append_quoted(out, turn_kind_name(value.ticket.owner.kind));
                out.push_back(',');
                append_count(out, value.ticket.owner.generation);
                out.push_back(',');
                append_quoted(out, operation_name(value.op));
                out.push_back(',');
                append_count(out, value.ticket.sequence);
            }
            out.push_back(']');
            return out;
        },
        identity);
}

// reduction(r): [attempted, identity(subject), identity(expected), phase].
// The presented subject is the event's identity, not the blocker's.
std::string reduction_text(TraceIdentity const& subject, RejectedReduction const& reduction) {
    std::string out = "[";
    append_quoted(out, reduction_name(reduction.attempted));
    out.push_back(',');
    out += identity_text(subject);
    out.push_back(',');
    out += identity_text(reduction.expected);
    out.push_back(',');
    append_quoted(out, phase_name(reduction.phase));
    out.push_back(']');
    return out;
}

std::string close_code_text(CloseCode const& code) {
    std::string out = "[";
    append_quoted(out, memory_name(code.memory));
    out.push_back(',');
    append_quoted(out, close_point_name(code.checkpoint));
    out.push_back(',');
    if (code.diagnostic.has_value()) {
        append_quoted(out, fault_kind_name(*code.diagnostic));
    } else {
        out += "null";
    }
    out.push_back(']');
    return out;
}

// A normal receipt is "ok"; a fault or close keeps its own alternative.
std::string completion_text(CompletionCode const& completion) {
    return std::visit(
        [](auto const& value) -> std::string {
            using Value = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<Value, std::monostate>) {
                return "\"ok\"";
            } else if constexpr (std::is_same_v<Value, FailureCode>) {
                std::string out = "[\"fault\",";
                append_quoted(out, fault_kind_name(value.kind));
                out.push_back(',');
                append_quoted(out, extent_name(value.extent));
                out.push_back(']');
                return out;
            } else {
                std::string out = "[\"close\",";
                append_quoted(out, memory_name(value.memory));
                out.push_back(',');
                append_quoted(out, close_point_name(value.checkpoint));
                out.push_back(',');
                if (value.diagnostic.has_value()) {
                    append_quoted(out, fault_kind_name(*value.diagnostic));
                } else {
                    out += "null";
                }
                out.push_back(']');
                return out;
            }
        },
        completion);
}

} // namespace

std::string project_resident(Trace const& trace) {
    return std::visit(
        [&trace](auto const& event) -> std::string {
            using Event = std::decay_t<decltype(event)>;
            constexpr Mark mark = Event::mark;
            auto const& subject = event.subject;

            auto const fields = subject_fields(subject);
            auto const& turn = fields.turn;
            auto const& generation = fields.generation;
            auto const& effect_kind = fields.effect_kind;
            auto const& effect_sequence = fields.effect_sequence;
            std::optional<std::uint64_t> round = trace.round;

            if constexpr (mark == Mark::admission_refused) {
                round.reset(); // a refusal is never round-scoped
            }

            std::string decision;
            if constexpr (mark == Mark::queued_user) {
                append_quoted(decision, event.status); // queued message_id
            } else if constexpr (mark == Mark::reserved) {
                append_quoted(decision, turn_kind_name(subject.kind));
            } else if constexpr (mark == Mark::admission_refused) {
                decision.push_back('[');
                append_quoted(decision, turn_kind_name(event.status.requested));
                decision.push_back(',');
                append_quoted(decision, admission_name(event.status.reason));
                decision.push_back(']');
            } else if constexpr (mark == Mark::safe_point) {
                append_count(decision, event.status.acknowledged_prefix);
            } else if constexpr (mark == Mark::effect_submitted) {
                decision = "\"queued\"";
            } else if constexpr (mark == Mark::effect_rejected) {
                append_quoted(decision, enqueue_name(event.status));
            } else if constexpr (mark == Mark::effect_completed) {
                decision = completion_text(event.status);
            } else if constexpr (mark == Mark::batch_accepted) {
                decision = "null"; // calls are in accepted history
            } else if constexpr (mark == Mark::result_recorded) {
                decision.push_back('[');
                append_quoted(decision, event.status.id.value);
                decision.push_back(',');
                decision += event.status.tool_ok ? "true" : "false";
                decision.push_back(']');
            } else if constexpr (mark == Mark::stop_latched) {
                decision = "\"stop_after_batch\"";
            } else if constexpr (mark == Mark::local_reply_accepted) {
                append_quoted(decision, event.status.reply_id);
            } else if constexpr (mark == Mark::point_saved) {
                decision = "\"saved\"";
            } else if constexpr (mark == Mark::point_degraded) {
                decision = "\"degraded\"";
            } else if constexpr (mark == Mark::program_finished) {
                append_quoted(decision, exit_kind_name(event.status));
            } else if constexpr (mark == Mark::cleanup_pending) {
                decision = close_code_text(event.status);
            } else if constexpr ((mark == Mark::stale) || (mark == Mark::illegal)) {
                decision = reduction_text(subject, event.status);
            } else if constexpr (mark == Mark::released) {
                append_quoted(decision, turn_kind_name(subject.kind));
            } else if constexpr (mark == Mark::failure) {
                decision.push_back('[');
                append_quoted(decision, fault_kind_name(event.status.kind));
                decision.push_back(',');
                append_quoted(decision, extent_name(event.status.extent));
                decision.push_back(']');
            }

            std::string payload;
            payload.reserve(64 + decision.size() + (turn ? turn->size() : 0));
            payload.push_back('[');
            append_optional_quoted(payload, turn);
            payload.push_back(',');
            append_optional_count(payload, generation);
            payload.push_back(',');
            append_optional_count(payload, round);
            payload.push_back(',');
            append_quoted(payload, mark_name(mark));
            payload.push_back(',');
            append_optional_quoted(payload, effect_kind);
            payload.push_back(',');
            append_optional_count(payload, effect_sequence);
            payload.push_back(',');
            payload += decision;
            payload.push_back(']');
            return payload;
        },
        trace.observation);
}

} // namespace pal::native_v1
