#pragma once
#include "resident_slot.hpp"
#include "transfer.hpp"
#include "pal_native/ir_ref.hpp"
#include "pal_native/ingress.hpp"
#include "effect_values.hpp"
#include <lease/lease.hpp>
namespace pal::native_v1 {
using ResidentPayloads = EffectPayloads<history::RegisteredBody, ir::ResponseRef>;
using UserInput = ResidentPayloads::UserInput;
using AcceptedText = ResidentPayloads::AcceptedText;
using TextRef = ResidentPayloads::TextRef;
using MidTextRef = ResidentPayloads::MidTextRef;
using TerminalFailure = ResidentPayloads::TerminalFailure;
using Open = ResidentPayloads::Open;
using Preflight = ResidentPayloads::Preflight;
using Interject = ResidentPayloads::Interject;
using Generate = ResidentPayloads::Generate;
using CompactionRefused = ResidentPayloads::CompactionRefused;
using Compact = ResidentPayloads::Compact;
using Batch = ResidentPayloads::Batch;
using Answer = ResidentPayloads::Answer;
using Accept = ResidentPayloads::Accept;
using PresentUpdate = ResidentPayloads::PresentUpdate;
using Reply = ResidentPayloads::Reply;
using Effect = std::variant<Request<Open>, Request<Preflight>, Request<Interject>,
                            Request<Generate>, Request<Accept>, Request<Invoke>, Request<SealRound>,
                            Request<Reply>, Request<CloseTurn>, Request<PresentUpdate>,
                            Request<OpenBackground>, Request<Compact>>;

// Borrowed by exactly one Resident. submit transfers one owned call on queued;
// otherwise no work or callback, and no claim about a provider or outbox. Never
// block the FF loop on a Python await. The callback captures its original ticket;
// a stale or duplicate receipt cannot publish, free or retry another operation.
class EffectPort {
    template <class, class> friend class ResidentSlot;
    struct Operations {
        bool (*supports_compaction)(EffectPort const* self) noexcept;
        bool (*requires_persistence)(EffectPort const* self) noexcept;
        Enqueue (*submit)(EffectPort* self, Effect effect) noexcept;
        void (*cancel_generation)(EffectPort* self, Ticket ticket) noexcept;
        void (*stop_latched)(EffectPort* self, Lease owner) noexcept;
    };
    Operations const* const ops_;
    explicit EffectPort(Operations const* ops) noexcept : ops_(ops) {}
    template <class Slot> static constexpr Operations bind() noexcept {
        return {
            [](EffectPort const* self) noexcept -> bool {
                if constexpr (requires { Slot::get(self)->supports_compaction(); }) {
                    static_assert(noexcept(Slot::get(self)->supports_compaction()));
                    return Slot::get(self)->supports_compaction();
                } else
                    return false;
            },
            [](EffectPort const* self) noexcept -> bool {
                if constexpr (requires { Slot::get(self)->requires_persistence(); }) {
                    static_assert(noexcept(Slot::get(self)->requires_persistence()));
                    return Slot::get(self)->requires_persistence();
                } else
                    return true;
            },
            [](EffectPort* self, Effect effect) noexcept -> Enqueue {
                static_assert(noexcept(Slot::get(self)->submit(transfer::move(effect))));
                return Slot::get(self)->submit(transfer::move(effect));
            },
            [](EffectPort* self, Ticket ticket) noexcept -> void {
                static_assert(noexcept(Slot::get(self)->cancel_generation(transfer::move(ticket))));
                return Slot::get(self)->cancel_generation(transfer::move(ticket));
            },
            [](EffectPort* self, Lease owner) noexcept -> void {
                if constexpr (requires { Slot::get(self)->stop_latched(transfer::move(owner)); }) {
                    static_assert(noexcept(Slot::get(self)->stop_latched(transfer::move(owner))));
                    return Slot::get(self)->stop_latched(transfer::move(owner));
                }
            },

        };
    }

  protected:
    ~EffectPort() = default;

  public:
    EffectPort(EffectPort const&) = delete;
    EffectPort& operator=(EffectPort const&) = delete;
    [[nodiscard]] lease::access::exclusive_access<EffectPort> bind_effects() {
        return lease::access::make_rw(*this);
    }
    // Fixture ports may deliberately lack real compaction. A production
    // owner declares this capability rather than synthesizing a compact.
    bool supports_compaction() const noexcept {
        return ops_->supports_compaction(this);
    }
    bool requires_persistence() const noexcept {
        return ops_->requires_persistence(this);
    }
    Enqueue submit(Effect effect) noexcept {
        return ops_->submit(this, transfer::move(effect));
    }
    // Idempotent request to abandon this unaccepted generation, not evidence of
    // cancellation or permission to issue another request before it settles.
    void cancel_generation(Ticket ticket) noexcept {
        return ops_->cancel_generation(this, transfer::move(ticket));
    }
    // An accepted batch keeps its authority, while optional recovery work
    // in its business owner can observe the exact matching stop boundary.
    void stop_latched(Lease owner) noexcept {
        return ops_->stop_latched(this, transfer::move(owner));
    }
};

} // namespace pal::native_v1
