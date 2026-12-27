#pragma once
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
  public:
    [[nodiscard]] lease::access::exclusive_access<EffectPort> bind_effects() {
        return lease::access::make_rw(*this);
    }
    // Fixture ports may deliberately lack real compaction. A production
    // owner declares this capability rather than synthesizing a compact.
    virtual bool supports_compaction() const noexcept {
        return false;
    }
    virtual bool requires_persistence() const noexcept {
        return true;
    }
    virtual Enqueue submit(Effect) noexcept = 0;
    // Idempotent request to abandon this unaccepted generation, not evidence of
    // cancellation or permission to issue another request before it settles.
    virtual void cancel_generation(Ticket) noexcept = 0;
    // An accepted batch keeps its authority, while optional recovery work
    // in its business owner can observe the exact matching stop boundary.
    virtual void stop_latched(Lease) noexcept {}
    virtual ~EffectPort() = default;
};

} // namespace pal::native_v1
