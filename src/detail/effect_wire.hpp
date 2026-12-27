#pragma once

#include "pal_native/effects.hpp"
#include "json.hpp"
#if defined(PAL_NATIVE_HISTORY_PAYLOAD) || defined(PAL_NATIVE_MODEL_SERVICE)
#include "pal_native/prompt_ir.hpp"
#endif

#include <initializer_list>
#include <stdexcept>
#include <string_view>
#include <utility>

// Shared serialized form of one typed native effect, not a second domain IR.
namespace pal::native_v1::wire {
using namespace detail::json;

class WireFault : public std::runtime_error {
  public:
    explicit WireFault(Fault f) : std::runtime_error(f.diagnostic), fault(std::move(f)) {}
    Fault fault;
};

inline std::string quote(std::string_view text) {
    std::string out;
    append_quoted(&out, text);
    return out;
}

inline std::string join(char first, char last, std::initializer_list<std::string_view> fields) {
    std::string out(1, first);
    for (auto field : fields) {
        if (out.size() != 1)
            out += ',';
        out += field;
    }
    out += last;
    return out;
}

inline std::string payload(Ticket const& t, std::initializer_list<std::string_view> tail) {
    std::string out = "[" + quote(t.owner.turn_id) + ',' + std::to_string(t.owner.generation) +
                      ',' + std::to_string(t.sequence);
    for (auto field : tail) {
        out += ',';
        out += field;
    }
    out += ']';
    return out;
}

inline std::string user_text(UserInput const& input) {
    return input.text ? quote(*input.text) : "null";
}

inline std::string ingress(std::vector<UserInput> const& prefix) {
    std::string out = "[";
    for (auto const& input : prefix) {
        if (out.size() != 1)
            out += ',';
        out += join('{', '}',
                    {"\"message_id\":" + quote(input.message_id), "\"text\":" + user_text(input),
                     "\"binding\":" + quote(input.binding)});
    }
    out += ']';
    return out;
}

[[noreturn]] inline void malformed(std::string_view field) {
    // The call already crossed into Python. A bad receipt does not prove that an
    // effect was not applied, including when a close stage cannot be decoded.
    throw WireFault({FaultKind::schema, Extent::uncertain,
                     "invalid Portal session value: " + std::string(field)});
}

template <class T> T const& as(JsonValue const& value, std::string_view label) {
    if (auto item = std::get_if<T>(&value.content))
        return *item;
    malformed(label);
}

inline JsonValue const& field(JsonValue const& value, std::string_view label) {
    JsonValue const* result = nullptr;
    for (auto const& [key, item] : as<JsonObject>(value, "object")) {
        if (key == label) {
            if (result)
                malformed(label);
            result = &item;
        }
    }
    if (!result)
        malformed(label);
    return *result;
}

inline bool has_field(JsonValue const& value, std::string_view label) {
    bool found = false;
    for (auto const& [key, item] : as<JsonObject>(value, "object")) {
        (void)item;
        if (key == label) {
            if (found)
                malformed(label);
            found = true;
        }
    }
    return found;
}

inline std::string const& text(JsonValue const& value, std::string_view key) {
    return as<std::string>(field(value, key), key);
}

inline bool boolean(JsonValue const& value, std::string_view key) {
    return as<bool>(field(value, key), key);
}

inline std::uint64_t handle(JsonValue const& value, std::string_view key) {
    auto const& token = as<std::string>(value, key);
    std::uint64_t id = 0;
    auto end = token.data() + token.size();
    auto parsed = std::from_chars(token.data(), end, id);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !id)
        malformed(key);
    return id;
}

template <class E>
E tag(std::string_view value, std::initializer_list<std::pair<std::string_view, E>> allowed) {
    for (auto [name, code] : allowed)
        if (name == value)
            return code;
    malformed(value);
}

inline FaultKind fault_kind(std::string_view name) {
    using enum FaultKind;
    return tag<FaultKind>(name, {{"schema", schema},
                                 {"stale", stale},
                                 {"unavailable", unavailable},
                                 {"revoked", revoked},
                                 {"cancelled", cancelled},
                                 {"outbox_rejected", outbox_rejected},
                                 {"closure_pending", closure_pending},
                                 {"transport", transport},
                                 {"unsupported", unsupported}});
}

inline ClosePoint close_point(std::string_view name) {
    using enum ClosePoint;
    return tag<ClosePoint>(name, {{"saved", saved},
                                  {"degraded", degraded},
                                  {"unconfirmed", unconfirmed},
                                  {"not_attempted", not_attempted}});
}

inline std::string_view exit_name(ExitKind kind) {
    switch (kind) {
    case ExitKind::completed:
        return "completed";
    case ExitKind::interrupted:
        return "interrupted";
    case ExitKind::aborted:
        return "aborted";
    }
    throw WireFault({FaultKind::schema, Extent::not_applied, "invalid close exit kind"});
}

inline Point point(JsonValue const& r) {
    using enum Persistence;
    return {tag<Persistence>(
        text(r, "point"),
        {{"saved", saved}, {"degraded", degraded}, {"not_required", not_required}})};
}

struct EncodedEffect {
    std::string_view operation;
    std::string arguments;
};

inline std::uint64_t decimal_id(std::string_view token) {
    std::uint64_t result = 0;
    auto parsed = std::from_chars(token.data(), token.data() + token.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != token.data() + token.size() || !result)
        throw std::invalid_argument("identity must be a positive uint64 decimal");
    return result;
}

#if defined(PAL_NATIVE_HISTORY_PAYLOAD) || defined(PAL_NATIVE_MODEL_SERVICE)
inline std::string presentation(AcceptedText const& source, bool terminal) {
    auto result =
        ir::present_terminal_text(source.response, source.bytes, terminal,
                                  [](std::string_view body, std::string_view reason) {
                                      return "[" + quote(body) + "," + quote(reason) + "]";
                                  });
    if (auto* error = std::get_if<ir::Error>(&result))
        return "{\"kind\":" +
               quote(error->kind == ir::ErrorKind::limit ? "unavailable" : "schema") +
               ",\"error\":" + quote(error->diagnostic) + "}";
    return std::get<std::string>(std::move(result));
}
#endif
enum class EffectWireContract { live, legacy_edge };
template <class Op>
EncodedEffect encode(Op const& op, Ticket const& t, std::uint64_t round,
                     EffectWireContract contract = EffectWireContract::live) {
    if constexpr (std::is_same_v<Op, Open>) {
        return {"open", payload(t, {quote(op.opening.message_id), user_text(op.opening),
                                    quote(op.opening.binding)})};
    } else if constexpr (std::is_same_v<Op, OpenBackground>) {
        return {"open_background", payload(t, {std::to_string(op.opening.reference)})};
    } else if constexpr (std::is_same_v<Op, Preflight>) {
        if (contract == EffectWireContract::legacy_edge)
            return {"preflight", payload(t, {})};
        return {"preflight", payload(t, {std::to_string(round),
                                         op.mode == RoundMode::finalization ? "true" : "false"})};
    } else if constexpr (std::is_same_v<Op, Interject>) {
        return {"interject", payload(t, {ingress(op.prefix)})};
    } else if constexpr (std::is_same_v<Op, Generate>) {
        if (contract == EffectWireContract::legacy_edge)
            return {"generate", payload(t, {std::to_string(round)})};
        return {"generate", payload(t, {std::to_string(round),
                                        op.mode == RoundMode::finalization ? "true" : "false"})};
    } else if constexpr (std::is_same_v<Op, Compact>) {
        return {"compact",
                payload(t, {std::to_string(round), std::to_string(op.budget.target_input_budget),
                            std::to_string(op.budget.reserved_output_tokens),
                            op.limit_reached ? "true" : "false"})};
    } else if constexpr (std::is_same_v<Op, Accept>) {
        if (contract == EffectWireContract::legacy_edge)
            return {"accept",
                    payload(t, {std::to_string(round), quote(std::to_string(op.draft.value))})};
        return {"accept", payload(t, {std::to_string(round), quote(std::to_string(op.draft.value)),
                                      op.mode == RoundMode::finalization ? "true" : "false"})};
    } else if constexpr (std::is_same_v<Op, Invoke>) {
        if (contract == EffectWireContract::legacy_edge)
            return {"invoke",
                    payload(t, {std::to_string(round), quote(std::to_string(op.batch.value)),
                                quote(op.id.value)})};
        return {"invoke",
                payload(t, {std::to_string(round), quote(std::to_string(op.batch.value)),
                            std::to_string(op.position.index), std::to_string(op.position.count),
                            std::to_string(op.position.sequence), quote(op.id.value)})};
    } else if constexpr (std::is_same_v<Op, SealRound>) {
        if (contract == EffectWireContract::legacy_edge)
            return {"seal_round", payload(t, {std::to_string(round)})};
        auto* batch = std::get_if<BatchRef>(&op.round);
        return {"seal_round", payload(t, {std::to_string(round),
                                          batch ? quote(std::to_string(batch->value)) : "null"})};
    } else if constexpr (std::is_same_v<Op, Reply>) {
#if defined(PAL_NATIVE_HISTORY_PAYLOAD) || defined(PAL_NATIVE_MODEL_SERVICE)
        if (op.text.source.response)
            return {"reply",
                    payload(t, {std::to_string(round), quote(std::to_string(op.text.value)),
                                "\"terminal\"", presentation(op.text.source, true)})};
#endif
        return {"reply", payload(t, {std::to_string(round), quote(std::to_string(op.text.value)),
                                     "\"terminal\""})};
    } else if constexpr (std::is_same_v<Op, PresentUpdate>) {
#if defined(PAL_NATIVE_HISTORY_PAYLOAD) || defined(PAL_NATIVE_MODEL_SERVICE)
        if (op.text.source.response)
            return {"present_update",
                    payload(t, {std::to_string(round), quote(std::to_string(op.text.value)),
                                presentation(op.text.source, false)})};
#endif
        return {"present_update",
                payload(t, {std::to_string(round), quote(std::to_string(op.text.value))})};
    } else if constexpr (std::is_same_v<Op, CloseTurn>) {
        return {"close_turn", payload(t, {quote(exit_name(op.kind)), quote(op.reason)})};
    }
}

template <class Op> EncodedEffect encode(Request<Op> const& req, std::uint64_t round) {
    return encode(req.input, req.ticket, round);
}

inline JsonValue parse_terminal(std::string_view encoded, std::string_view success) {
    auto decoded = JsonParser(encoded).document();
    if (!decoded)
        malformed("terminal JSON");
    auto const& status = text(*decoded, "status");
    if (status == "fault") {
        using enum Extent;
        throw WireFault({fault_kind(text(*decoded, "kind")),
                         tag<Extent>(text(*decoded, "extent"), {{"not_applied", not_applied},
                                                                {"applied", applied},
                                                                {"uncertain", uncertain}}),
                         text(*decoded, "diagnostic")});
    }
    if (status != success)
        malformed("status");
    return std::move(*decoded);
}

inline NeedsCompaction compaction_advice(JsonValue const& value) {
    auto input = as<std::int64_t>(field(value, "target_input_budget"), "target_input_budget");
    auto output =
        as<std::int64_t>(field(value, "reserved_output_tokens"), "reserved_output_tokens");
    if (input < 0 || output < 0)
        malformed("compaction budget");
    return {static_cast<std::uint64_t>(input), static_cast<std::uint64_t>(output)};
}

template <class Op> typename Op::Result decode_result(Op const& op, JsonValue const& r) {
    if constexpr (std::is_same_v<Op, Open> || std::is_same_v<Op, OpenBackground> ||
                  std::is_same_v<Op, SealRound>) {
        return point(r);
    } else if constexpr (std::is_same_v<Op, Preflight>) {
        auto const& advice = text(r, "advice");
        if (advice == "prepared")
            return Prepared{};
        if (advice == "needs_compaction")
            return compaction_advice(r);
        if (advice == "terminal_failure")
            return TerminalFailure{TextRef{handle(field(r, "text"), "text")}};
        malformed("advice");
    } else if constexpr (std::is_same_v<Op, Interject>) {
        auto count = as<std::int64_t>(field(r, "acknowledged_prefix"), "acknowledged_prefix");
        if (count < 0 || std::uint64_t(count) > op.prefix.size())
            malformed("acknowledged_prefix");
        return {static_cast<std::size_t>(count)};
    } else if constexpr (std::is_same_v<Op, Generate>) {
        // Distinct result records: a private draft or provider-backed compact
        // advice, never accepted assistant content in the latter case.
        bool draft = has_field(r, "draft"), advice = has_field(r, "advice"),
             failure = has_field(r, "failure_text");
        if (unsigned(draft) + unsigned(advice) + unsigned(failure) != 1)
            malformed("generation result alternative");
        if (failure)
            return TerminalFailure{TextRef{handle(field(r, "failure_text"), "failure_text")}};
        if (advice) {
            if (text(r, "advice") != "needs_compaction")
                malformed("generation advice");
            return compaction_advice(r);
        }
        return DraftRef{handle(field(r, "draft"), "draft")};
    } else if constexpr (std::is_same_v<Op, Compact>) {
        auto const& outcome = text(r, "kind");
        if (outcome == "installed")
            return CompactionInstalled{};
        if (outcome == "refused")
            return CompactionRefused{TextRef{handle(field(r, "text"), "text")}};
        malformed("compact result");
    } else if constexpr (std::is_same_v<Op, Accept>) {
        auto const& kind = text(r, "kind");
        if (kind == "answer")
            return Answer{TextRef{handle(field(r, "text"), "text")}};
        if (kind != "batch")
            malformed("kind");
        Batch batch{BatchRef{handle(field(r, "batch"), "batch")}, {}, {}};
        for (auto const& value : as<JsonArray>(field(r, "calls"), "calls")) {
            auto const& id = as<std::string>(value, "call_id");
            if (id.empty())
                malformed("call_id");
            for (auto const& previous : batch.ordered_calls)
                if (previous.value == id)
                    malformed("duplicate call_id");
            batch.ordered_calls.push_back(CallId{id});
        }
        if (batch.ordered_calls.empty())
            malformed("calls");
        auto const& mid = field(r, "mid_text");
        if (!std::holds_alternative<std::nullptr_t>(mid.content))
            batch.mid_text = MidTextRef{handle(mid, "mid_text")};
        return batch;
    } else if constexpr (std::is_same_v<Op, Invoke>) {
        auto const& id = text(r, "call_id");
        if (!op.position.valid() || id != op.id.value)
            malformed("call_id");
        return {CallId{id}, boolean(r, "tool_ok"),
                has_field(r, "stop_after_batch") && boolean(r, "stop_after_batch"),
                has_field(r, "finalization_required") && boolean(r, "finalization_required")
                    ? ToolLoopAdvice::finalize
                    : ToolLoopAdvice::continue_loop};
    } else if constexpr (std::is_same_v<Op, Reply>) {
        if (has_field(r, "delivery_rejected")) {
            auto const& reason = text(r, "delivery_rejected");
            if (reason.empty() || has_field(r, "reply_id") || has_field(r, "stream_update_id"))
                malformed("delivery_rejected");
            return DeliveryRejected{reason};
        }
        if (has_field(r, "stream_update_id")) {
            auto const& id = text(r, "stream_update_id");
            if (id.empty() || has_field(r, "reply_id"))
                malformed("stream_update_id");
            return StreamAccepted{id};
        }
        auto const& id = text(r, "reply_id");
        if (id.empty())
            malformed("reply_id");
        return OutboxAccepted{id};
    } else if constexpr (std::is_same_v<Op, PresentUpdate>) {
        if (!boolean(r, "presented"))
            malformed("presented");
        return {};
    } else if constexpr (std::is_same_v<Op, CloseTurn>) {
        CloseReceipt receipt{MemoryClosed{}, close_point(text(r, "checkpoint")), std::nullopt};
        auto const& diag = field(r, "diagnostic");
        if (!std::holds_alternative<std::nullptr_t>(diag.content))
            receipt.diagnostic =
                CloseDiagnostic{fault_kind(text(diag, "kind")), text(diag, "diagnostic")};
        auto const& memory = text(r, "memory");
        auto const& reason = receipt.diagnostic ? receipt.diagnostic->diagnostic : op.reason;
        if (memory == "pending")
            receipt.memory = ClosePending{reason};
        else if (memory == "unconfirmed")
            receipt.memory = CloseUnconfirmed{reason};
        else if (memory != "closed")
            malformed("memory");
        if (memory == "pending" && receipt.checkpoint != ClosePoint::not_attempted)
            malformed("pending memory checkpoint");
        return receipt;
    }
}

// A malformed or lost response is uncertain, never evidence of non-application.
template <class Op> Terminal<Op> fault_terminal(Fault fault) {
    if constexpr (std::is_same_v<Op, CloseTurn>) {
        if (fault.extent == Extent::not_applied)
            return {ClosePending{fault.diagnostic}, ClosePoint::not_attempted,
                    CloseDiagnostic{fault.kind, fault.diagnostic}};
        return {CloseUnconfirmed{fault.diagnostic}, ClosePoint::unconfirmed,
                CloseDiagnostic{fault.kind, fault.diagnostic}};
    } else
        return fault;
}

template <class Op> Terminal<Op> decode(Op const& op, std::string_view encoded) {
    try {
        return decode_result(
            op, parse_terminal(encoded, std::is_same_v<Op, CloseTurn> ? "close" : "ok"));
    } catch (WireFault const& error) {
        return fault_terminal<Op>(error.fault);
    }
}

} // namespace pal::native_v1::wire
