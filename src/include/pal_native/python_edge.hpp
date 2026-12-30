#pragma once

#include "resident.hpp"
#include "fixture_contract.hpp"
#include <memory>

namespace pal::native_v1 {

// The wire corpus stores only inline envelopes. Bind to the production
// input here, leaving both native attachment handles empty.
inline UserInput bind_fixture_input(FixtureInput input) {
    return {std::exchange(input.message_id, {}), std::exchange(input.text, {}),
            std::exchange(input.binding, {})};
}
inline std::optional<UserInput> fixture_input(FixtureCorpus const& corpus, std::size_t index) {
    auto found = read_fixture_input(corpus, index);
    if (!found)
        return std::nullopt;
    return bind_fixture_input(transfer::move(found).value());
}

// python_boundary_edge owns the production edge: one in-process Portal CPython binding,
// not an RPC per token. Pin and validate fixed operation schemas and sync/async
// adapters at startup. Use the interpreter/asyncio owner for Python values;
// submit merely enqueues. No method probing or alternate signature on error.
// Completion/cancel capacity is reserved. Wrong session, ticket, operation,
// malformed result or invalid/expired handle cannot advance L1 or another turn.
//
// Compose only narrow production Python ports: Prompt IR, compiler/preflight,
// projection prepare/accept/abandon, post-hook codec result and native replay;
// MemoryService + ResidentHistory and its encrypted checkpoint/journal; Execution
// dispatch/published-capability check at use; opening TurnDeliveryBinding and
// ChannelRuntime.queue_reply. Substitute only external model frames, tool bodies
// and remote transport with deterministic fixtures. No compose_runtime/PalCore
// behind the native driver. A registered method never grants execution authority.
// Adapter keeps call arguments, artifacts, assistant IR and projection draft on
// their owning side. Draft is adopted/discarded once; batch/results, text and
// binding references expire after their last effect/turn cleanup. No shadow L1.
// Accept observes the canonical assistant only after publication, consistent with
// its send receipt; keep-alive remains out of band. Invoke validates next call ID,
// pairs actual tool-domain errors as results. Uncertain transport is NOT a result.
// Round seal includes trailing tool contexts before a checkpoint. CloseTurn ends
// projection and returns CloseReceipt: report RAM settlement and the observed
// close checkpoint independently, including pending+degraded if both are known.
// If a failed close skipped the save, report not_attempted, not degraded. Preserve
// known stages on transport loss. CloseUnconfirmed is not retried, even during
// shutdown. EdgeClose is a shutdown report, not a way to clear a Resident fence.
// Use the supplied pinned Portal binding, not a surrogate ABI. If unavailable,
// report the missing dependency before opening the session. Each session opens
// its verified fixture view and one evidence writer; finalize after the last
// observation. At a restart gate seal the recoverable evidence cut before
// signaling the driver. A failed/overflowed writer cannot finalize as complete.
// Record the verified corpus digest with evidence.
// Restart repairs interrupted context through existing restore; no tool dispatch.
class PythonEdge {
    EffectPort* (*const port_)(PythonEdge*) noexcept;

  protected:
    template <class Session>
    explicit PythonEdge(std::in_place_type_t<Session>) noexcept
        : port_([](PythonEdge* self) noexcept -> EffectPort* {
              return &static_cast<Session*>(self)->effects_;
          }) {}

  public:
    auto bind_effects() {
        return port_(this)->bind_effects();
    }
    Enqueue submit(Effect value) noexcept {
        return port_(this)->submit(transfer::move(value));
    }
    void cancel_generation(Ticket ticket) noexcept {
        port_(this)->cancel_generation(transfer::move(ticket));
    }
    static std::unique_ptr<PythonEdge> open(EdgeConfig const&);
    // Driver forwards every native Observer record once while its Trace is valid.
    // Bounded, nonblocking on the FF loop; account for any loss as incomplete
    // evidence. Join producer before closing edge. The Python reference writer
    // captures equivalent semantic boundaries directly from its own resident.
    virtual void observe_native(Trace const&) noexcept = 0;
    virtual bool wait_at(Gate) = 0; // driver thread only, not FF or Python owner
    virtual void release(Gate) = 0;
    // After Resident join, release gates, settle local delivery diagnostics
    // separately, perform clean-shutdown checkpoint, join asyncio worker, release
    // references under the GIL, then release interpreter resources. Idempotent.
    // Never manufacture delivered on transport error. Evidence includes canonical
    // requests, ordered schemas/replay/prefix and cache-routing inputs before I/O,
    // per-call issue/result records and local vs remote outcomes in evidence_dir.
    virtual EdgeClose close_and_join() = 0;
    virtual ~PythonEdge() = default; // concrete destructor also joins
};

} // namespace pal::native_v1
