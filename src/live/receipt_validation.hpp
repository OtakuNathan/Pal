#pragma once
#include "pal_native/owner_values.hpp"
#include <algorithm>
#include <limits>
#include <type_traits>

namespace pal::native_v1::live {
inline bool valid_fault(Fault const* value) noexcept {
    return value->kind >= FaultKind::schema && value->kind <= FaultKind::unsupported &&
           value->extent >= Extent::not_applied && value->extent <= Extent::uncertain;
}
// The validator depends on the shape of the operation and receipt, never
// on access to the owners. Exercise it on both inline and pinned values.
template <class Payloads> struct EffectReceipts {
    using MidTextRef = typename Payloads::MidTextRef;
    using TerminalFailure = typename Payloads::TerminalFailure;
    using Interject = typename Payloads::Interject;
    using CompactionRefused = typename Payloads::CompactionRefused;
    using Batch = typename Payloads::Batch;
    using Answer = typename Payloads::Answer;
    using Accept = typename Payloads::Accept;
    // An owner receipt is a value of the existing resident terminal algebra. No
    // callback, JSON object, or Python identity crosses the native completion
    // contract. The pending effect supplies the operation against which it is
    // validated before one exact terminal enters FF.
    using ReceiptVariant =
        std::variant<Fault, Point, Prepared, NeedsCompaction, TerminalFailure, Merged, DraftRef,
                     CompactionInstalled, CompactionRefused, Batch, Answer, RecordedResult,
                     UpdatePresented, OutboxAccepted, StreamAccepted, DeliveryRejected,
                     CloseReceipt>;
    struct EffectReceiptValue {
        ReceiptVariant value;
        std::optional<DraftRef> accepted_draft{};
    };
    template <class Op> static Terminal<Op> effect_fault(Fault fault) {
        if constexpr (std::is_same_v<Op, CloseTurn>) {
            auto diagnostic = CloseDiagnostic{fault.kind, fault.diagnostic};
            if (fault.extent == Extent::not_applied)
                return {ClosePending{transfer::move(fault).diagnostic}, ClosePoint::not_attempted,
                        transfer::move(diagnostic)};
            return {CloseUnconfirmed{transfer::move(fault).diagnostic}, ClosePoint::unconfirmed,
                    transfer::move(diagnostic)};
        } else
            return fault;
    }
    static bool valid(FaultKind kind) noexcept {
        return kind >= FaultKind::schema && kind <= FaultKind::unsupported;
    }
    static bool valid(Persistence point) noexcept {
        return point >= Persistence::saved && point <= Persistence::not_required;
    }
    static bool valid(ClosePoint point) noexcept {
        return point >= ClosePoint::not_attempted && point <= ClosePoint::unconfirmed;
    }
    static bool valid(Point const* point) noexcept {
        return valid(point->persistence);
    }
    static bool valid(NeedsCompaction const* budget) noexcept {
        constexpr auto maximum =
            static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
        return budget->target_input_budget <= maximum && budget->reserved_output_tokens <= maximum;
    }
    static bool valid(DraftRef const* ref) noexcept {
        return ref->value != 0;
    }
    static bool valid(TerminalFailure const* failure) noexcept {
        return failure->explanation.value != 0;
    }
    static bool valid(CompactionRefused const* refusal) noexcept {
        return refusal->explanation.value != 0;
    }
    static bool valid(Answer const* answer) noexcept {
        return answer->final_text.value != 0;
    }
    static bool valid(OutboxAccepted const* receipt) noexcept {
        return !receipt->reply_id.empty();
    }
    static bool valid(StreamAccepted const* receipt) noexcept {
        return !receipt->update_id.empty();
    }
    static bool valid(DeliveryRejected const* receipt) noexcept {
        return !receipt->diagnostic.empty();
    }
    static bool valid(Batch const* batch) noexcept {
        if (!batch->handle.value || batch->ordered_calls.empty())
            return false;
        if (auto mid = std::get_if<MidTextRef>(&batch->mid_text); mid && !mid->value)
            return false;
        for (std::size_t i = 0; i < batch->ordered_calls.size(); ++i) {
            auto const* call = &batch->ordered_calls[i];
            if (call->value.empty())
                return false;
            for (std::size_t j = 0; j < i; ++j)
                if (batch->ordered_calls[j].value == call->value)
                    return false;
        }
        return true;
    }
    static bool valid(CloseReceipt const* receipt) noexcept {
        if (!valid(receipt->checkpoint) ||
            (receipt->diagnostic && !valid(receipt->diagnostic->kind)))
            return false;
        return !std::holds_alternative<ClosePending>(receipt->memory) ||
               receipt->checkpoint == ClosePoint::not_attempted;
    }
    template <class T> static bool valid(T const*) noexcept {
        return true;
    }

    template <class Op, class T>
    static bool operation_valid(Op const* op, T const* value) noexcept {
        if constexpr (std::is_same_v<Op, Interject> && std::is_same_v<T, Merged>)
            return value->acknowledged_prefix <= op->prefix.size();
        else if constexpr (std::is_same_v<Op, Invoke> && std::is_same_v<T, RecordedResult>)
            return op->position.valid() && value->id.value == op->id.value &&
                   (value->advice == ToolLoopAdvice::continue_loop ||
                    value->advice == ToolLoopAdvice::finalize);
        else
            return valid(value);
    }
    // Any malformed receipt is uncertainty, never a fabricated not-applied
    // observation. Existing CloseTurn residues preserve both independent stages.
    template <class Op>
    static Terminal<Op> terminal_value(Op operation, EffectReceiptValue receipt) {
        auto malformed = [] {
            return effect_fault<Op>({FaultKind::schema, Extent::uncertain,
                                     "typed effect receipt does not match pending operation"});
        };
        if (receipt.accepted_draft) {
            if constexpr (std::is_same_v<Op, Accept>) {
                if (receipt.accepted_draft->value != operation.draft.value)
                    return malformed();
            } else
                return malformed();
        }
        return std::visit(
            [operation = transfer::move(operation), malformed]<class T>(T value) -> Terminal<Op> {
                if constexpr (std::is_same_v<T, Fault>)
                    return valid_fault(&value) ? effect_fault<Op>(transfer::move(value))
                                               : malformed();
                else if constexpr (std::is_same_v<Op, CloseTurn>) {
                    if constexpr (std::is_same_v<T, CloseReceipt>) {
                        if (!valid(&value))
                            return malformed();
                        if (!value.diagnostic) {
                            if (auto* pending = std::get_if<ClosePending>(&value.memory);
                                pending && pending->reason.empty())
                                pending->reason.assign(operation.reason);
                            if (auto* uncertain = std::get_if<CloseUnconfirmed>(&value.memory);
                                uncertain && uncertain->reason.empty())
                                uncertain->reason.assign(operation.reason);
                        }
                        return value;
                    } else
                        return malformed();
                } else if constexpr (std::is_constructible_v<typename Op::Result, T>) {
                    if (!operation_valid(&operation, &value))
                        return malformed();
                    return typename Op::Result(transfer::move(value));
                } else
                    return malformed();
            },
            transfer::move(receipt).value);
    }
};
// The owner-work lane has its own receipt algebra and exact attempt identity.
struct OwnerReceiptValue {
    std::variant<Fault, OwnerEventBatch, OwnerDispatchResult, OwnerTimerResult> value;
};
inline bool valid_owner_batch(OwnerEventBatch const* batch, std::size_t capacity) noexcept {
    if (batch->events.size() > capacity)
        return false;
    for (auto e = batch->events.begin(); e != batch->events.end(); ++e)
        if (!e->reference || e->kind < OwnerEventKind::user || e->kind > OwnerEventKind::ordinary)
            return false;
    return true;
}
template <class Op> OwnerTerminal<Op> terminal_owner_value(Op op, OwnerReceiptValue receipt) {
    using Result = typename Op::Result;
    if (auto* fault = std::get_if<Fault>(&receipt.value); fault && valid_fault(fault))
        return std::get<Fault>(transfer::move(receipt).value);
    if (auto* result = std::get_if<Result>(&receipt.value)) {
        bool ok = true;
        if constexpr (std::is_same_v<Op, ScanSources>)
            ok = valid_owner_batch(result, op.capacity);
        else if constexpr (std::is_same_v<Op, DispatchOwnerEvent>) {
            ok = result->disposition >= OwnerDispatchDisposition::settled &&
                 result->disposition <= OwnerDispatchDisposition::refused &&
                 valid_owner_batch(&result->derived, op.capacity);
        }
        if (ok)
            return std::get<Result>(transfer::move(receipt).value);
    }
    return Fault{FaultKind::schema, Extent::uncertain,
                 "typed owner receipt does not match pending operation"};
}
}
