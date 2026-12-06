#pragma once

#include "resident.hpp"
#include <filesystem>
#include <memory>

namespace pal::native_v1 {

// Frozen shared C++ contract. The corpus and evidence formats have separate
// implementations; neither session implements a private copy of either format.
enum class Wire { openai_completion, anthropic_messages };
enum class Replay {
    ordinary,
    priority_and_barriers,
    stale_teardown,
    stop_before_accept,
    stop_after_accept,
    restart,
    revoked_tool,
    outbox_rejection,
    remote_failure,
    transport_loss,
    long_history
};
struct ReplayInput {
    Replay script;
    Wire wire;
};
// python_boundary_corpus alone authors and supplies the immutable corpus. A selection is
// not data: resolve it once, then pass the SAME content-addressed file to every
// incarnation, including the production Python oracle. SHA-256 covers all bytes
// (no external mutable inputs): normalized ingress, ordered schemas, raw wire
// frames, tool/transport responses, fault/gate schedule and long-fixture data.
// The package is read-only, outside runtime/evidence roots; its lifetime covers
// every child. Missing slice or digest/selection mismatch fails before effects.
// Both Python sessions use pal_native_corpus.pyi's exact records and correlation
// rules: model sends/frames by ordinal, tool bodies by accepted call_id, remote
// responses by bound local reply_id, schedule by Gate and occurrence. Its
// ReplayName/WireName/GateName/FaultName literals are Replay/Wire/Gate/FaultKind
// spellings. No session-specific parsing or synthesis. Cursors and gates are
// local to each run; C++ fixture_input exposes only the indexed ingress view.
struct FixtureCorpus {
    ReplayInput selection;
    std::filesystem::path file;
    std::string sha256;
};
FixtureCorpus select_fixture(ReplayInput);
// Public view of the native driver's inputs, not a second fixture generator.
// Read the indexed normalized envelope from the verified package; nullopt at end.
std::optional<UserInput> fixture_input(FixtureCorpus const&, std::size_t index);
// Root is a fresh private experiment directory or the SAME experiment's closed
// recovery fixture. Never open a current Pal installation. Factory owns rollback
// on failure (diagnostic exception); no work accepted before validated restore.
struct EdgeConfig {
    FixtureCorpus corpus;
    std::filesystem::path temporary_root, evidence_dir;
    std::size_t capacity;
};
// Launch description for python_boundary_reference's separately runnable production-Python
// reference adapter. executable + literal arguments (no shell, no native loop or
// embedded bridge) bind the verified corpus file/digest and THIS private root and
// evidence directory. The child uses the production Python resident with the
// same external bytes/order and gates; it writes its corpus digest, causal trace,
// canonical request/L1 evidence and local/remote receipts there. A restart child
// atomically publishes evidence_dir/restart-ready.v1 (the corpus SHA-256 in
// lowercase hex and LF) only after both the durable round point and its evidence
// cut are recoverable. It then waits for driver termination on first incarnation;
// next incarnation restores the same point. The marker is not a final manifest.
// Launch itself starts no process. Caller spawns, monitors and reaps; child exits
// nonzero with diagnostics on invalid configuration, missing input or run failure.
struct ReferenceLaunch {
    std::filesystem::path executable;
    std::vector<std::string> arguments;
};
ReferenceLaunch reference_launch(EdgeConfig const&);

// Public logical artifact format v1. python_boundary_evidence is the sole format owner
// for BOTH writers and the reader. Consumers need only the run's evidence_dir;
// they must not parse private filenames or re-normalize records. Read after
// writers join/child exit; restart retains the verified pre-crash cut and adds
// a new incarnation, never treats a truncated tail as a successful complete run.
enum class EvidenceOrigin { native, reference };
enum class EvidenceLane { resident, history, provider, tool, outbox, delivery, closure };
struct EvidenceId {
    std::uint64_t incarnation; // 1-based in this run, increment on restart
    EvidenceLane lane;
    std::uint64_t ordinal; // 1-based observation order within incarnation/lane
    bool operator==(EvidenceId const&) const = default;
};
struct EvidenceRecord {
    EvidenceId id;
    std::vector<EvidenceId> causes; // sorted unique immediate semantic prerequisites across lanes
    std::string payload;            // comparable UTF-8 JSON array, specified below
    bool operator==(EvidenceRecord const&) const = default;
};
struct EvidenceHeader {
    EvidenceOrigin origin;
    ReplayInput selection;
    std::string corpus_sha256;
};
// read_evidence opens a complete v1 artifact, validates its identity, schema,
// required observations for the selected fixture/terminal path, lane continuity
// and causal links. Unknown version, missing bytes/record, wrong digest/origin,
// unresolved link, writer overflow or incomplete finalization is a diagnostic
// exception (including from next()), never an empty comparable stream. Unexpected
// observations are retained for comparison, not filtered to match the fixture.
class EvidenceReader {
  public:
    virtual EvidenceHeader header() const = 0;
    // Owned value, ordered by (incarnation, lane in declaration order, ordinal).
    // EOF only after validated end. Does not load the full long run into memory.
    virtual std::optional<EvidenceRecord> next() = 0;
    virtual ~EvidenceReader() = default;
};
std::unique_ptr<EvidenceReader> read_evidence(std::filesystem::path const& evidence_dir,
                                              FixtureCorpus const&, EvidenceOrigin expected);

// Both session owners feed observed fields and causes to pal_native_evidence's
// streaming writer on their Python owner. To submit a native resident event,
// python_boundary_evidence projects the captured Trace to the unrelabeled v1
// resident JSON array below. Call off the resident loop; no retained reference.
// The writer applies the same identity/encoding policy as for the reference path.
std::string project_resident(Trace const&);

// Payload arrays begin [turn, generation, round, ...]; session events use null
// for absent fields, turns use their opening ID, rounds are 1-based. Lane tails:
// resident [mark, effect_kind_or_null, effect_sequence_or_null, decision_or_status]:
//   project Trace::observation, subject and round using the per-Mark v1 mapping
//   in resident.hpp. The Python reference maps its observed decision/receipt to
//   that SAME alternative and field order, including the admission_refused and
//   failure subject rules in resident.hpp. Neither writer fills absent prefix
//   fields from the current owner or ticket. Trace::detail is diagnostic only:
//   never copy/parse it, omit a required status, or infer one from later events.
// history [boundary, ordered_L1_turns] at admission, round, close and restore:
//   canonical accepted production IR incl. ordered messages, pair IDs and replay;
// provider [actual_body, prefix_items, ordered_tool_schemas, native_replay, route]:
//   actual_body = ["bytes",base64] of serialized request, or ["json",value] of the
//   actual codec payload before offline send if transport takes structured JSON.
//   prefix_items are the ordered provider-visible stable prefix items, route the
//   actual cache-routing inputs. Never derive a fresh request from final text;
// tool [issue_or_result_or_fault, call_id, name, arguments_or_result_or_fault];
// outbox [accepted_or_rejected_or_uncertain, reply_id_or_null, binding, text];
//   terminal Reply only. PresentUpdate uses the local continuing-text path on
//   the opening binding and returns UpdatePresented or its own Fault. Record
//   present_update in resident evidence; neither success nor failure creates an
//   outbox/delivery record, local_reply_accepted mark or fixture reply:N slot.
// delivery [delivered_or_failed_or_uncertain, reply_id, status_or_fault];
// closure [exit_kind, memory_state, close_point, fault_kind_or_null, extent,
//   admission_fenced]; memory_state is "closed", "pending" or "unconfirmed".
// Missing local acceptance is not a delivery event. Record only observed stages.
// Faults compare by kind and operation-specific extent, not exception spelling.
// Mark/enum tags use declaration spellings; null means absent, not an empty
// object/list. Capture original evidence; expose comparable JSON with Python
// json.dumps(ensure_ascii=False, allow_nan=False, separators=(',', ':'),
// sort_keys=False) over production field order. Preserve object member and array
// order, absent vs null, Unicode and all actual wire bytes; base64 is RFC 4648
// standard padded. Compare body representation tag too. No sorting of messages,
// schemas, tools, results or prefix items. Lane order and causes retain actual
// causality (issue->result, accepted->issued, outbox->delivery, point->restore,
// close->release); independent worker timestamps are not causal ordering.
//
// Exclusions are limited to capture-only origin, filenames/roots, host/PID,
// clocks/timings, metrics and diagnostic prose (including Trace::detail), never
// the typed TraceObservation status, offending/expected identity, or other semantic fields.
// Never compare ciphertext, addresses or temporary paths as artifact identity.
// Fixture-supplied turn/message/call/binding IDs and all provider-visible IDs,
// clocks, text, replay, payload and routing bytes compare verbatim. Only opaque
// runtime-generated IDs in non-wire identity fields (turn/message/reply) are
// relabeled by identity kind and first definition ordinal in their producing
// lane, consistently at all references; preserve aliasing, never rewrite text.
// Production-only bookkeeping timestamps outside wire/fixture data compare by
// event order, not wall time. No blanket timestamp/ID/path removal from payloads.

struct EdgeClose {
    Persistence checkpoint;
    std::vector<Fault> unresolved;
};
// Fixture-only rendezvous. Reached by actual effect handling, not sleep timing.
// wait returns false if the session closes/fails before reaching this occurrence.
// For the two lease races hold only the package's declared gate occurrence;
// earlier unselected reaches pass. wait_at/release rendezvous with that hold,
// not the first raw reach of the same Gate. The driver applies the shared
// lease-race program in pal_native_corpus.pyi; the endpoint does not post it.
enum class Gate { model_stream_open, first_tool_in_flight, accepted_round_saved, delivery_pending };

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
class PythonEdge : public EffectPort {
  public:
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
    ~PythonEdge() override = default; // concrete destructor also joins
};

} // namespace pal::native_v1
