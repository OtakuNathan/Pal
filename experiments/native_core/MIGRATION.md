# Historical resident scheduling migration

The [full cutover plan](../../docs/native_resident_cutover_plan.md) supersedes
the transitional ownership rules below. The candidate uses the installed
[standalone bootstrap](bootstrap/README.md). Only the private differential
harness may retain a Python resident or delegate core business operations to
legacy Python owners. Plugin facades and sidecars keep their explicit contracts.

The original experiment moved control and scheduling into C++ and retained
Python implementations behind typed effect contracts. The following notes
describe that experiment.

## Fixed boundaries

- **Flux Foundry** is the resident executor and async orchestration foundation.
  Use its execution/continuation primitives for native asynchronous work; do not
  introduce a second resident scheduler. A Python coroutine may run on its
  owning interpreter loop and return one typed completion to FF.
- **Jacquard** owns every state machine: generate the C++ transition relation
  from one specification and verify its declared properties with TLA+/TLC.
  Business guards, payload invariants and effects remain explicit runtime
  obligations; structural checks do not prove arbitrary C++ guards.
  Inventory-only checks are not TLC verification.
- **Portal** supplies typed cross-language and RPC boundaries. Runtime scheduling
  and domain semantics are not Portal responsibilities. Owner-local references
  are preferred to moving full prompts, model streams or Python objects across
  the boundary unnecessarily.
- **Sidecars remain separate processes**. Resident-to-sidecar interaction stays
  RPC-only; never embed sidecar implementation, import its private runtime into
  the resident, or bypass its RPC authority. Portal typed RPC can be used for
  native resident clients while preserving the existing service contracts.
- C++ is contract-first: explicit ownership, typed outcomes, stable identities,
  bounded admission, and a defined cancellation/close disposition precede an
  implementation. JSON at an IR boundary is acceptable where a typed contract
  defines the schema and ownership; it must not become a second business IR.
- **No C++ exceptions in the target native core.** Fallible operations return
  typed outcomes, retain failure extent and never hide failures as success.
  Prepare/validate/no-fail-commit and RAII replace exception-driven recovery.
  The existing throwing native candidates (including IR/JSON conversion) and
  any handwritten lifecycle machines are explicit migration debt. Production
  admission requires exception-disabled build evidence and Jacquard/TLC checks,
  not just a successful build of the current candidate. See [contributor
  rules](AGENTS.md).

## Native conformance gates (initial migration snapshot)

The exception-free and generated-machine rules apply to the target, including
all migrated resident C++ modules. The initial stage was not yet conformant.
The later follow-ups and verification records below supersede the earlier
implementation and admission status; do not read the historical descriptions
as a current capability inventory:
IR parse/decode/encode/seal now return explicit typed outcomes and the
standalone IR target compiles with exceptions disabled. Common shape request
admission, Count response parsing, lower JSON exchange and the request-local
semantic draft now return typed outcomes; a dedicated exception-disabled
driver tests these actual implementations. The same driver now exercises
the actual Completion and Anthropic JSON/SSE decoders, including malformed
wire values. Anthropic block transitions have generated topology and guarded
TLC checks. The Responses and Gemini JSON/SSE decoders now use typed outcomes and
generated item/block/step transitions with guarded TLC checks as well.
All four complete model shape images, shared IR, registry and model host
now build in a consistent exception-disabled ABI mode
(`PAL_NATIVE_MODEL_NOEXCEPT`, strict Portal closure checks and optional Lease
checking). The payload-enabled native wheel uses this mode: the CPython
bridge forwards owning typed host values through a separate native host
library; FF/Portal invocation implementation never enters the Python
exception-enabled translation unit. Request encoding and wire storage refusal return typed outcomes;
wire JSON validates UTF-8, finite values and bounded depth before serializing.
The actual `kernel/resident.cpp` translation unit now compiles with
`-fno-exceptions` in the normal Python-linked extension and standalone
drivers. Its typed factory settles worker/loop admission before publication;
owner receipt sinks return explicit delivery outcomes. External effect
callbacks pin a small revocable FF receipt route rather than the resident
address: admission closes and all participating deliveries leave before
the unique resident owner expires. A copied stale callback invoked after
actual destruction is covered by the exception-disabled ASan/UBSan test. The legacy throwing
C++ constructor/receiver adapters exist only in exception-enabled
compatibility builds. The core object has no C++ exception-dispatch imports;
STL allocation/length/system-error helpers remain a dependency/OOM audit,
not a claim that every allocation is recoverable. The normal Python-linked
model service still uses the exception-enabled ABI mode, and the Python
bridge, other native owners and generic transport bridges still need a
bounded-allocation and exception-disabled dependency/build audit. Do not enable `JSON_NOEXCEPTION`
merely to replace invalid-input exceptions with process aborts.

The generated `ResidentPhase`, `WebSocketPhase`, `HistoryCutTxn` and
`CompactRunPhase`, `TurnPublication`, `HistoryRoundPhase`,
`ExecutionGatePhase`, `ExecutionGateTicket`, `ExecutionMountPhase` and
`ExecutionWorkerPhase` relations and their TLA+ models are a start, not a blanket proof of the core. The WebSocket connection/admission phase is generated and guard-tested.
Its lower operation reservation, owned receiver pin and result delivery,
and the libuv handle anchor/partial initialization/drain lifecycle now
also have generated relations and guarded positive/negative TLC checks.
The connection wrapper and FF awaitable transfer owning submission
capabilities rather than escaping a naked connection or receiver reference.
The cross-thread compatibility bridge's independent operation reservation,
entry detachment and physical wake lifecycle are now generated as well.
A waiting caller pins its exact record across registry erasure, and lower
receipt ownership must join before close can erase that record. Both
actual WebSocket translation units compile with exceptions disabled. The native host/shape stream and observation phases, JSON Count exchange
and semantic draft also use generated relations with bounded TLC checks and
negative mutants. The resident turn program now dispatches receipt-driven
events through generated `TurnProgramPhase`, including the terminal release
edge; its guarded TLC model verifies accepted-before-execution, draft and call
inventory, joined receipt, stop and release authority. The four native shape
decoders' nested block/item transitions have separate generated models.
Deadline transfers now also own a generated `TimerTransferPhase`; a
shutdown settles every admitted registry record, including accepted arm
commands not yet reduced by FF. Late arm commands are inert after the exact
receipt, and owner callbacks retain separate due authority. Positive TLC and
six ownership mutants verify this relation. A previously reproducible
concurrent timer-receipt deficit (15 missing in the focused TSan stress)
no longer reproduced over 1,000 stress rounds; a deterministic blocked-owner
test exercises shutdown of all transferred, unarmed records in the actual
exception-disabled kernel. Other unconverted lifecycle obligations remain
production admission gates. Separate stateless value transformations and payload guards
from transition authority. This list identifies known debt, not an exhaustive
machine inventory. The optional immutable native Execution dispatch
index does not introduce a state machine. Its optional FF-owned native
lifecycle gate moves occupancy, writer preference and one-use ticket
authority into the generated relations above; bounded safety models and
negative cases pass TLC. The optional registry authority now commits
revision and mount membership/revocation on the same FF lane. The
Python immutable callback payload is captured under its existing
publication lock. Native worker claim/cancel/settlement now pins the
parent lifecycle ticket until the owner accepts actual compatibility
executor-completion evidence. Native result rules now own the pure
effect, kind, retry and validation-branch relation. Native output rules
also own the character budget plan, exact visible file-span geometry
and metadata inclusion. The immutable discovery catalog owns full compiled
search/read/provider projections and normalized visibility filtering. These
value transforms add no state machines.
Python callback execution, authored validation, raw payload ownership and
full history selection remain migration gates. Direct native history recipes
now also feed the FF-owned budget and usage-boundary cache without Python
settled-content serialization or fingerprint scans. Provider Count on the direct route now uses joined FF auxiliary receipts
and native wire projection. Responses now projects opaque windows, exact covered-preamble suppression,
route-bound effort updates and model sampling/instructions/reasoning options
in its native converter. Separate generation/compact wire caches preserve
the exact logical adjacency of omitted configuration updates; frozen
segments do not grant write permission to already sealed bytes. The direct
Responses compact model operation now runs source/successor Count and
Compact on the shared FF receipt path, with pure native logical-preamble
and effort evidence and provider attempt reporting. No Python wire
encode or SDK worker is used on this admitted route; Python still owns
the window installation and cross-request budget, tier and adapter
guards. Direct request compilation now also validates opaque replay, native
window and effort-route admission and accepted call inventory through the
same FF-owned immutable budget facts. Both original and hook-transformed
projections are checked independently. Official Responses standalone
explicit/hybrid compact cache controls now belong to the native shape;
remaining handoff/replay policy and other shape-specific policies remain
migration gates. Keep the existing
rollout/rollback path intact while retiring it.

## Cutover sequence and evidence

| Area | Current implementation / remaining admission condition |
| --- | --- |
| Native scheduling | FF/libuv resident and generated Jacquard phase graph own chat, background, source/dispatch work, timer callbacks, exclusive control claims, reset, temporary-turn admission and shutdown. Native deadlines and exact receipts are joined on the same executor. The Python owner holds domain effects, not an independent resident scheduler. |
| Shared ordinary effects | `NativeRoundEffects` now runs the existing `AgentTurnRuntime`/`TurnExecutor`, real Execution, Memory, history and channel effects asynchronously via the live native transport without constructing a Python resident or turn program. Keep extending semantic parity, including compaction, provider failure, full output and lifecycle behavior. |
| Memory, output and recovery | Keep existing L1, history and channel authority; complete semantic parity for interjection, tool context, local reply acceptance, interruption, durable cuts and restoration. The isolated `Generate`/`Accept` split must never publish an abandoned contribution. |
| Full resident features | `NativeCoreHost` mounts the actual `CORE_CONTROL` and bound package observation source. Manual compact, model-change transactions, reset and `/btw` take native leases; the temporary turn runs a second transient native resident, with borrowed read-only business services. Existing module-generation and registry lifecycle effects remain on the owner loop. Older third-party callers handing native admission an arbitrary Python turn program are explicitly unsupported; typed observations are the replacement. |
| Production integration | Both paths share bootstrap/runtime configuration, history, provider and sidecar RPC contracts. `pal run --native-core` requires the extension; an explicit native wheel selects native with plain `pal run`, while `--python-core` is rollback. A portable wheel without the extension still selects Python. Production path and private startup/stop are exercised without touching a running resident. Strict isolated differential mismatches still require investigation before rollout against real workloads. |
| Performance | Compare individually running native and Python resident paths on identical work, measuring local dispatch/settlement latency, CPU, idle/peak PSS and crossing costs. Do not interpret combined differential-process PSS or unmatched workloads as savings. |

Do not mark the migration complete because the isolated chat executable builds
or because local developer tests pass. Both complete behavior and ownership must
be verified at the production entrypoint. The existing strict evidence reader
and comparator continue to expose genuine mismatches; evidence never fabricates
observations only to achieve equality.

## Production bridge status

The fixture's synchronous interpreter owner cannot serve as the production
event source loop: it blocks while waiting for a fixture call and does not run
channel or module coroutines when idle. The production bridge needs a different
transport for the same typed effect contract, not a second turn program.

The opt-in `_pal_native_resident` Portal extension now uses a bounded native
mailbox between FF and the Python business owner with a descriptor wakeup (no
polling and no GIL acquisition on FF). The owner loop receives ticketed effect
attempts and returns one terminal, with a distinct attempt identity even for a
known close retry using the same ticket. The same mailbox delivers cancellation,
background admission/join and coherent view changes. Stop quiesces FF while the
owner continues to settle effects; joined teardown does not wait for Python with
the interpreter locked. `NativeRoundEffects` adapts the resolved production
services instead of building a second turn program.

One-shot timers now use the same native FF/libuv owner loop, with native
deadline and cancellation capacity separate from turn ingress. A Portal timer
notice retains its slot until its callback is consumed or withdrawn on the
business owner. The Python scope registry holds only callbacks and exact
module-generation guards, not a deadline heap. `ControlRequests` now depends
on the timer scope and delivery contracts rather than on `PalCore` or its
`MainLoop`. The resident's built-in event sources expose optional bounded
drain capacity without changing the legacy plugin source API or sidecars.
`owner_work.hpp` defines the separate typed scan/dispatch/callback contract.
The joined FF-owned lane coalesces producer readiness, reserves batch capacity,
and dispatches one exact event or native timer callback at a time while the
turn effect lane may independently await. Raw user references count in the
native admission check; the `more` and `unscanned_users_possible` observations
are distinct. `ClassifiedEventSource` is an optional typed declaration for
ordinary-only producers, so even a one-slot source queue can admit an actual
background job. Native retains the same refused-full user reference without
rerunning business preparation; control and timer work can pass it. The
original event and callback business effects execute only on the Python owner
loop, not on FF. Legacy overflow remains unoffered owner-local data until
native capacity is supplied. Stop returns unissued references, joins the active
owner operation and consumes the timer dispositions before the stopped notice.

The live turn contract includes typed automatic `Compact` effects for both
preflight and generation-budget advice. Native counts installation generations
and controls retries; Memory retains its atomic installation, projection and
history authority. The fixture-only port deliberately does not synthesize a
compact. Stop at a sealed batch ends that batch's publication authority before
the next generation. Native manual context-change admission uses its own exact exclusive claim.

Native control claims give idle operations, manual context change and
memory maintenance an exact exclusive hold rather than a mutable barrier
name. The Portal broker withdraws cancelled caller claims and joins matching
release receipts. `NativeControlTransactions` runs the real manual compact and maintenance
token effects under native authority. `NativeCoreHost` mounts these services
and uses the real `CORE_CONTROL`, including the full set of resident commands.
Native reset takes a quiescence claim, joins the old turn and owner handler,
then invokes the existing Memory/history reset, retaining its exact release
even if the initiating UI coroutine is cancelled. Temporary turns have an
independent native slot and transient resident; they do not mutate main L1.
Startup arms native deadlines but withholds service ownership until recovery
and channel startup settle. Shutdown joins native effects before disposing the
real service owners and checkpoints the resident state.

The live production host owns no `MainLoop`, `TurnManager`, Python turn
program or Python admission queue. Module registration and business callbacks
stay on their owning interpreter loop. Preview deltas have no canonical L1 or
tool authority; a terminal stream carries its own local update receipt, not a
fabricated ordinary reply ID. Hard budget/provider failures return typed
explanations without accepting a failed draft.

The production package offers a native wheel build with a versioned Portal
contract. See [live/README.md](live/README.md) for build, isolated verification
and rollback. A real installed runtime must not be replaced or restarted as
part of a development test.

## Phase II: native data plane and resident authority

The agreed continuation uses the existing native wheel/NativeCoreHost, not a
new executable or an independently scheduled runtime. Keep the original
sidecars and their RPC wire contracts. Python remains the bootstrap,
extension/Facade and legacy rollback owner; it is not an additional resident
scheduler. All new native state uses typed values, explicit lifetime authority,
and prepare/validate/no-fail-commit. External operations retain typed effect
evidence even when local rollback is possible.

The integration order and gates are:

1. **Observable baseline:** real private Python/native corpus runs, no
   suppression of strict evidence; fix discrepancies at the actual producer
   boundary. Compile and test native resident contract v2.
2. **Transport:** [generic native HTTP](transport/README.md) on the existing
   FF/libuv loop, libcurl/OpenSSL, a bounded one-shot observation awaitable.
   Upper endpoint codecs own address, headers, model operations and terminal
   markers. The generic HTTP/SSE and WebSocket compatibility lanes now exist.
   The lower HTTP pool now has typed setup and SSE/stream failures,
   generated pool and SSE phases, and owning receiver pins (FF intrusive
   lifetime or true shared lifetime, never an escaping raw receiver).
   The actual HTTP/WebSocket lower and compatibility bridges compile without
   exceptions. Their generated receipt, cancellation, retirement and physical
   wake/handle lifecycles have guarded TLC and loopback coverage. Portal value
   facades carry owning request/action values and raw bytes, not data hex/JSON.
   The native wheel selects its declared generic HTTP and WebSocket
   capabilities during composition; explicit pilot variables retain the
   differential matrix. Upgrade refusal body completeness and provider-specific
   credential/continuation semantics remain explicit extension-policy
   boundaries; incomplete rejection evidence is never invented.
3. **Typed IR and extensions:** C++20 Prompt/LLM/Tool IR structs, closed
   variants for semantic parts, explicitly open JSON extension fields.
   nlohmann/json with compile-time adapters; use reserve before introducing
   arenas (context window is a hint, not a byte guarantee). Portal handles
   pin their native objects. All shape modules implement one common Portal
   `.def` model-service contract, with shape-owned backends/converters and
   model rules. The erased invocation retains its typed result; FF consumes
   it through Portal's existing invocation awaitable. A versioned C entry
   exports the bound service. Do not encode a Portal RPC wire frame for an
   in-process call just to dispatch it: external JSON remains converter-owned.
   A trusted, validated replacement publishes a generation through
   the native registry. The production native model host mounts
   the bound endpoint and pins its exact generation in one FF owner command;
   retire only after every old decoder, callback, and object has joined.
   The registry and individual generation state now use scoped Lease owners,
   typed admission and loader outcomes, and generated/verified Jacquard
   lifecycles. A dedicated no-exception host and test image exercise actual
   replacement, retirement and unload; the actual four shape images and
   actual live model host have a verified exception-disabled build mode.
   The live host uses owned IO ports (ABI 12 plus JSON-mode bit),
   a Lease-owned stream index, typed admission and lower join receipts.
   Generate stages the request; the first pull can submit only after the
   compatibility cancellation capability has been bound. A cancel before
   first pull never transmits. Stateless module, request-owned decoder
   state, resident-owned history and pools. Open typed codec identity, not a
   hard-coded provider switch in the core. The first isolated typed IR and
   ordinary JSON/SSE service modules for all four current shapes (text,
   standard tool calls/results, reasoning and explicitly enabled provider
   input counting) are now implemented in the bounded native candidate; see
   [IR](ir/README.md) and [common service](model/README.md).
   `PAL_NATIVE_MODEL_SERVICE_PILOT=1` selects the actual runtime's native
   generation path for admitted ordinary HTTP API-key requests. A real
   runtime loopback turn forbids the legacy frame and decoder paths.
   The old request compiler supplies a temporary semantic-wire proof:
   differing native encodings refuse before submission. This is not yet
   elimination of Python request projection in the compatibility route.
   The direct route, now selected by default for admitted bound endpoint
   and request capabilities, skips both Python wire encode and decode
   without manufacturing a compatibility payload. The generation stream now
   drives the same attempt rules directly on the caller event loop, through
   immutable per-stream pull mode and FF one-credit SPSC receipts, without
   an asyncio.to_thread iterator worker or an unbounded Python event queue.
   Repeated cancellation waits for exact native receipt settlement and
   abandoned consumers are disposed only after the producer joins. Typed
   Count and Compact share the same FF prepare/next/cancel/close receipts.
   Trusted replay aliases, accepted payload semantics and opaque Responses
   windows have native guards. Unported model/provider hooks and cache-wire
   policies remain an explicit pre-submission compatibility strategy.
4. **L/R and projection:** the isolated native effective-request handoff
   now has immutable L segment chains with scoped Lease read access and R
   batches. Each bound shape compiles L by immutable identity/ancestry;
   promotions append only new wire chunks, and nested seam blocks/system
   whitespace use sealed refs. The generic libcurl upload path consumes
   the resulting chunk manifest. See [model projection](model/README.md).
   The first live [HistoryRoot cut authority](history/README.md) now owns
   incarnation, cut identity/revision/position and replacement generation
   through a default-selected typed Portal binding when declared. C++ reservation/publish/abort
   is Jacquard-generated. The native compact-run owner arbitrates admission
   and publication; the selected typed L1 table owns turn/message values,
   visible streaming drafts and detached record publication under scoped
   Lease access. Existing compact payload construction and business guards
   remain Python. The live model host owns a bounded Lease table of frozen
   L tokens with exact replace/append/forget guards. Split requests pin the
   actual immutable L and send only R at Generate; old wire manifests stay
   owned by their prepared streams. The direct native pilot bypasses Python
   wire encode and decode for admitted basic no-wire-controls endpoints.
   Native closed L1 records now produce a cached visibility-filtered typed
   batch by exact record token. Portal transfers that immutable batch pin
   into the model host without a Python JSON roundtrip. The prepared recipe
   compares real owning batch identities, appending only new fragments.
   Core-produced recipe provenance is tied to the original effective
   message tuple; a model adapter that changes it revokes the recipe.
   The native direct route remains available via the compatibility-effective
   source when an artifact/continuity/model transformation cannot derive a
   native batch; diagnostics distinguish the two. Native budget and replay
   guards reuse immutable segment facts; split Count and Compact operate on
   the complete native projection. The facade still collects Python history
   views for prompt contributors, context visibility and diagnostics.
   Cache-marker/span policy, provider continuation and unported model
   extensions are explicit compatibility strategies. A replacement cold-materializes its new effective L;
   no stale content survives by matching an item count. Track submit/consumed/
   reclaim extent independently of provider acceptance, preserving libcurl
   as exclusive TLS/socket owner. Portal TCP ring remains for Portal wire
   transports, not an extra in-process serialization layer. Python fragment
   contributors, L2/L3 policy and sidecar RPC remain extension boundaries.
5. **Execution:** the optional native immutable dispatch generation,
   FF-owned lifecycle gate and atomic registry revision/mount publication
   are implemented and verified. A guarded tool admits its mount in the
   same grant operation. The optional worker authority serializes
   queued claim, cancellation and joined settlement on the same owner;
   a worker pins its parent lifecycle ticket through actual executor
   completion. The optional immutable native result plan now owns effect,
   kind, retry and output-validation branch decisions; repeated facts reuse
   cached native receipts. Native output geometry and metadata
   selection now project exactly the visible character spans; the
   snapshot store owns capture and retention (selected native below). The optional
   native discovery catalog now holds compiled full search, read-contract,
   provider schema and domain projections with exact generation identity.
   Native visibility selection returns alias identities. Native lexical,
   purpose, intent and spelling-recovery ranking now owns the prepared
   token facts and returns typed ranked identities and evidence.
   Python supplies author/tokenizer inputs and renders selected results.
   Native logical execution now owns semantic input clocks, result-owned
   file grants, mutation snapshots, turn contexts and request visibility
   on the existing FF lane, with detached typed restore candidates.
   Native result snapshot authority now owns immutable file identities,
   successor transfer, request/durable/restore retention, pending delivery,
   and exact retirement claims on that same FF owner. Read and write
   paths use scoped Lease access with no Python ownership map. The
   physical snapshot port now also owns bounded capture, native UTF-8
   stream intervals, SHA-256/fsync, preview read pins, exact-ticket
   retirement and fenced orphan sweep through FF/libuv and OpenSSL.
   Python/Pydantic Facade callback payload validation and authored plugin
   handlers intentionally remain at their extension boundary. Native dispatch,
   admission, result semantics and lifecycle ownership do not relocate a
   sidecar implementation into the resident. Basic production history/shape
   handoff is now native as above; full provider and request-policy coverage
   remains explicitly bounded. Preserve existing provider handlers and RPC,
   approval, file grants,
   output budgets and snapshot/effect receipts. Native result processing
   shares the Tool IR and the L1 commit contract, not a second tool protocol.
6. **Persistence:** the production-selectable v2 [mapped journal](persistence/README.md)
   now uses authenticated committed heads, mmap ciphertext-only reads,
   MessagePack typed set/delete/append records, OpenSSL AES-GCM with
   purpose-separated keys and per-attempt derived record keys/nonces,
   exclusive writer fence, synchronized baseline publication and joined
   old-generation retirement. The existing Python runtime can read/write
   v2, and explicit offline v1 import / verified legacy export are
   supported. No automatic migration of an existing v1 runtime, no dual
   authority, no plaintext mapped history. The native owner calculates
   indexed deltas and owns recovery state. When native L1 is selected,
   checkpoint capture passes only changed turn values plus exact ordered
   revision and reference metadata from a scoped Lease history owner;
   the storage lane independently validates its acknowledged base and
   installs prepared map nodes after commit, without touching stable L1
   payloads. Explicit rebase/restore/archive boundaries remain cold full
   materialization. Native resident checkpoints now submit owning values
   to FF and await exact one-credit descriptor receipts, with no Python
   compatibility worker crossing. The distinct synchronous Portal service
   remains for explicit offline use. Other module snapshots continue to
   cross their typed state-port boundaries; their payload ownership is not
   silently moved by the storage codec. Searchable archive and sidecar
   storage unchanged.

All gates require the matching existing Python behavior suites and native
lifecycle/failure tests. The installed native wheel must be verified in a
private runtime, including native→Python rollback. Measure independent
process PSS/CPU/p50/p95 on the same workload, not the combined fixture
processes. The native wheel freezes a composition profile before constructing
its owners: declared execution, snapshot, history and generic transport
capabilities are selected by default. Native v2 journal ownership is selected
for new roots or existing v2 roots, never by silently migrating legacy roots.
Any explicit supported pilot variable (including zero) selects the original
strict differential matrix. Normal composition also mounts the native model
host when declared, selects the direct shape path for admitted model/request
policies before preparing any operation, and explicitly selects the
compatibility route for unported provider hooks or wire policies. A refused
native operation is never retried through the other codec. The native owner cutover is verified for the declared profiles; this does
not eliminate Python extension policies or all facade history reads.
See [the verification record](MIGRATION_VERIFICATION.md) for exact
acceptance evidence and measured limitations.
See [dependency inputs](dependencies/README.md) for reproducing private builds
on a different workstation. A live host restart is an external activation
operation, never part of this development sequence.

## Follow-up: frozen surface and native prompt/visibility values

The next migration slice separates immutable model contracts from live routes.
The Bootstrap process freezes the direct provider face; newly grown tools are
indirect and use the live native registry. Incompatible direct mounts refuse
before publication without revoking the previous owner. `man_tool` replaces
`read_tool` on the model surface. Authored next-tool hints are compiled to
unbound call signatures; actual successful L1 publication supplies the only
success evidence, with retirement tied to the retained history records.

Native prompt placement/rendering and L1 epoch pins now own stable
instructions. Persona activation follows successful compact epochs rather than
process restarts. The L1 owner also supplies per-record visibility/proof
indexes and the active-round compaction guard. Warm stable rendering and
ordinary ToolDefinitionIR reconstruction are omitted. See [prompt](prompt/README.md)
and [history](history/README.md). Full history materialization at some Python
Facade/extension policies are not claimed eliminated. The remaining provider-
specific compatibility strategies are still explicit pre-admission decisions.

## Follow-up: direct owning FF/Portal mailbox values

The ordinary resident effect and owner-work lanes no longer serialize notices
or terminals through JSON. The wake descriptor drains an owning variant batch
through Portal. The owner returns explicit operation receipts; C++ validates
the admitted operation, handle/count domain, capacity, result alternative and
close-stage evidence before delivering the single FF terminal. Both ABI forms
share the exact attempt-consumption and mailbox-exposure paths. The new
terminal validation translation unit and driver build with exceptions disabled.
This changes the boundary representation rather than the Jacquard transition
relation. The old JSON endpoints remain explicit compatibility/isolated test
adapters; snapshot and join diagnostic JSON remain. Python business façades
still author terminal mappings and own plugin/service payloads. CPython argument
conversion and allocation failures remain adapter-level concerns, not proof
of strong allocation safety throughout the linked extension.

## Follow-up: native settled history selection

The ordinary admitted native-direct path now selects closed L1 on the native
table owner and passes exact immutable batch pins to the existing model-host
recipe. Repeated selection for the same closed publication epoch/input
returns an unchanged token under a read Lease, not a new history manifest.
Raw record/message reads are explicit compatibility operations on independent
immutable pins. Visibility membership and checklist evidence use indexed
facts; root submission suffix reads no longer materialize records before the
cut. The real default two-turn SSE loopback verifies that the prior history
is actually sent and never materialized as a Python selected record.

Remaining work is to move R construction/consumption and cut payload proofs
to the native owner, reduce detached identity and context contributor
assembly, and move admitted provider policies to their shape images. Authored
extension inputs, Sidecar RPC and portable restore remain explicit boundaries.

## Follow-up: native R submission proof and promotion planning

The existing native L1 table now captures and validates the exact advancing
R prefix directly over immutable typed values. It builds per-boundary
tool-closure facts in the canonical publication validation pass, extends
them on native round advance, and seeks the physical suffix without
materializing L or R in Python. A candidate epoch guards the R-only
identity transfer; the immutable proof fences the root/cut/table and
required accepted IDs. The existing Jacquard cut publication remains the
single mutation authority. Actual ordinary native HTTP/SSE admissions use
this proof without reading Python records. Explicit promotion positions
also use the owner index.

The next model-facing boundary is the native active projection/R batch
handoff to the model host and its budget owner, replacing the current
Python-authored R JSON input. Authored context/artifact/policy transforms
remain explicit compatibility or extension boundaries until migrated.

## Follow-up: native active R projection and model/budget handoff

The ordinary admitted L/R route now directly consumes the active table's
immutable projected batch through the native host and budget DTOs.
Visibility, region assignment and admitted wire metadata normalization
use the same native model projection contract as settled history.
Only externally authored tail messages cross the JSON compatibility
boundary. The host reuses the batch without a copy when the tail is empty;
the budget caches exact active-value facts independently of the stable
L recipe. The raw compatibility pin is detached and explicit.

The full resident-native goal remains open: Python still authors active
context and owns round/input/result Facade state; the IR mutation and
response acceptance boundary, model-specific policies, compact candidate
business values and resident management/initialization must be moved
under their native contracts. Sidecar RPC, decorated tool Facades and
authored extension behavior remain fixed interfaces.

## Follow-up: typed response acceptance and streaming IR append

The native model host now returns detached, core-sealed response, assistant
delta and immutable preview pins. A native terminal accepted without an
authored semantic transformation goes directly to the history round owner
and usage-boundary book. History derives the semantic kind, conversation
timestamp and provisional tool-call state at its owner. No Python-generated
assistant JSON is sent back for those native effects.

For streamed previews, the host's FF-owned joined pull appends each typed
observation to immutable balanced segments. A receipt pins its exact
preview without copying cumulative text; its part count, sequence and tool
presence travel as detached facts. Python provides the channel-facing delta
and an on-demand compatibility reader, not a growing parts accumulator.
When the existing nondeferred path publishes previews, the table appends to
its owner-local draft using the existing generated Update transition.
Sequence, duplicate identity, timestamp, closed-turn and terminal guards
remain separate runtime obligations. The default deferred path still
publishes only after acceptance, never on provider preview.

The Python terminal compatibility view, accepted-replay transform for
extension policies, tool-call Facade arguments, channel presentation, tool
result/message mutation, and remaining turn-executor business ownership are
still explicit boundaries. No new state machine or shape ABI was introduced.

## Follow-up: native tool-result publication and exact rollback

Tool Facade output enters as one canonical authored result part, not an
already native-owned turn snapshot. The current Portal contract transfers
fixed result fields (including snapshots, effect and optional authored
success guidance) as owning typed values, with JSON only for open structured
and context objects. It does not serialize and deserialize the whole result.
Old images retain an explicitly selected envelope compatibility contract. The history table checks pending call
identity, constructs the result message and conversation timestamp, and
prepares the replacement under the existing generated TurnPublication
contract. Its publication retires the open round, preserves the prior
visible messages, increments the revision, and updates the successful-tool
index. A dependent tool delivery retains a native immutable predecessor
pin only when rollback is possible; the exact successor token, table and
call bind rollback. Any subsequent same-record publication makes that
proof stale. No Python L1 read, whole-turn serialization or rollback
snapshot is needed on the direct route.

The snapshot owner consumes an opaque canonical native reference pin:
the Portal converter prepares typed reference validation and transfer
commands directly for the FF-owned ledger. The preflight rejects invalid
paths or substituted symlinks before history publication; exact reference
transfer follows publication under the existing conservative-on-failure
contract. Portable snapshot owners can explicitly read only reference
facts, and noncanonical legacy metadata selects that cold reader. A
legacy whole-turn listener selects compatibility before native admission.
The physical active record now holds an immutable series of sealed
message leaves plus a round draft. Common tool and context appends share
the entire previous visible prefix and seal only the new messages. Draft
advance reuses the sealed prefix; exact rollback retains its predecessor
series. See the physical R ownership and model-facing active ranges
follow-ups below.

## Follow-up: native user/context publication and active-record facts

The native history owner now accepts one typed context-append contract for
user interjections, tool-authored user-context batches and prompt-context
records. It checks source revision, role/identity, exact duplicate content,
closed tool-batch requirements and coverage state before publication.
No-change receipts retain the existing token and revision; a changed
receipt allocates a detached candidate under the existing generated
TurnPublication relation. The tool Facade cannot author developer-role
context via the user-context contract. Reference ownership uses the same
native pin transfer as tool results, and the pin itself now supplies the
destination turn identity to the native ledger.

Ordinary prompt assembly uses an owner-issued active record fact receipt
rather than a full Python L1 snapshot: exact revision, metadata, raw and
visible identities, last role, context records eligible for exclusion,
visible result/coverage facts, and a detached native raw pin. Targeted
checklist evidence has an explicit message reader. The active wire
projection consumes that exact token and shares the same raw pin. A
selected compatibility codec reads the complete active payload once only
when necessary. Old preamble discovery remains a cold upgrade path.

This removes the ordinary active-record Python materialization and native
context-write round trip, not the entire prompt-context business planner:
candidate revision/digest/coverage selection and checklist rendering are
still Python; the physical and model-facing active paths now retain
separate immutable leaves (see the later follow-ups).
Those remain migration obligations.

## Follow-up: native Prompt Context planning

The native history owner now consumes newly authored state/event candidate
values directly. It owns the portable-compatible source digest and
revision ledger, event identity deduplication, title allocation,
withdrawal/restoration, preamble baseline and boundary-exclusion decisions,
and checklist coverage/fact reconstruction. Rendered typed message parts
and coverage publish through the existing generated TurnPublication
relation, with the same identity/closed-batch guards and reference hooks.
A no-op returns the exact existing token and never creates a detached
publication.

The exact active token caches the visibility search and checklist location
index. Settled selection pins preserve immutable checklist evidence
positions, and a weak-identity-keyed owner cache reuses the derived
settled checklist facts without reparsing the same historical tool text
on subsequent rounds. The ordinary native plan does not read Python
history payloads, or serialize native preamble/state back to its owner.
User/tool reference context cannot acquire developer authority through
these changes; tool-authored context retains its separate user-only
append contract.

Python still converts newly authored plugin fragment values and preserves
the original canonical semantic JSON spelling for the digest boundary.
The portable planner remains the reference for differential checks and
explicit compatibility selections. General prompt fragment composition,
compatibility preamble views, active projection bookkeeping,
other TurnExecutor business logic and compact orchestration remain
migration obligations.

## Follow-up: resident native record closure and replay repair

Native history now performs discard, delivered conversation-reply
metadata, and normal/interrupted/aborted terminal closure. Owner-issued
scalar existence/membership and position identity avoid touching Python
history views just to decide whether to discard, acknowledge or close.
The native FF resident-close effect uses these facts and the native
publication receipt; it does not request a legacy returned L1 record.
The public Python methods keep their explicit compatibility return views.

The close transaction preserves the frozen normal-settlement prefix,
checks complete tool protocol, filters completed tool contexts against
the recorded results, retains unfinished draft evidence outside the
replayable transcript, and uses exact owner-bound rollback proofs after a
dependent retirement callback refusal. Unchanged message vectors are
reused for metadata-only replies, appended-draft discard and closures
that require no message rewrite. Actual changed contiguous batches still
have local copy costs.

Revoked call repair is shape-owned: all four images export a shared
stateless typed descriptor, and the history owner performs a scoped
trusted-image invocation on the cold closure path. The core does not
dispatch by provider or reconstruct native replay in Python. The
portable repair and complete L1 return views remain differential/cold
compatibility paths; a payload-only build lacking images selects that
path before admission. Native repairs never silently fall back after
failure. The generated publication relation's new guarded
RecordClosureRollback model exercises token/authority/closed-protocol
safety with negative mutants, in addition to actual record tests.

Remaining native migration includes the rest of TurnExecutor business
effects and state ownership, resident lifecycle/bootstrap, compact
construction and installation, model policy surfaces, and segmented
active storage. All four shape images now have specialized compiled
stream-envelope field/tag recognition using the common JSON token
scanner. The generic ordered JSON parser remains for the explicitly
retained open replay subtrees, non-stream responses and cold terminal/
provider-error evidence; it is not a fallback for failed typed parsing.

## Follow-up: bounded native TurnExecutor stagnation ownership

The native resident and its transient native side-turn each construct
an independent native stagnation owner before admission. The current
authored Portal observation transfers canonical open argument/structured
bytes and fixed tool name/provider, success and output text as typed values.
For an exact accepted native tool call, the Portal observation instead
carries its sealed response pin and part/call identity. The guard resolves
that part synchronously and streams the native argument object in Python
canonical key order (including exact integer and floating-point spelling).
Small objects sort stack indices; larger/nested objects reuse bounded
guard-owned scratch, without copying or modifying the sealed JSON. An
explicitly authored call has no native locator authority; it retains the
authored path, as do images predating the accepted observation contract.
A refused locator never retries as a Python digest or advances the guard.
The native guard streams CPython-compatible ASCII JSON escapes directly
into a reused SHA-256 context; ordinary large output does not allocate a
whole serialized result or compute a Python digest. Arbitrary extension
payloads retain their exact authored canonical bytes, including the legacy
noise-filter and numeric spelling rules. Earlier images accept the explicit
prehashed observation contract. Digest failure refuses before window
mutation; the same observation returns the verdict, matched signature
window and immediate consecutive-repeat fact together. The resident no longer owns a Python
list of historical tool execution records, or queries the guard a second
time just to decide the discovery hint.

The native owner retains only the largest needed recent window (including
the two-record advisory), grows storage lazily and replaces old ring
slots. Repeat/oscillation precedence, exact wider-window predicates and
legacy invalid-configuration refusal remain differential with the Python
reference. The existing generated turn-lifecycle relation still owns
admission/close; the ring is a bounded data reducer, not another lifecycle
state machine. Guard cleanup is independent of snapshot/visibility
cleanup at native close, and the transient owner cannot observe the
main turn's window. The portable process remains available in explicit
Python/sidecar paths. The authored plugin payload and normalization of
its open fields remain Facade work; this is not a claim that the entire
TurnExecutor or those Facades have been migrated.

## Follow-up: shape-certified terminal replay pin

The native model service ABI advances to 13 (retaining the JSON exception
mode bit). A terminal shape observation explicitly declares whether its
replay already represents exactly the accepted semantic contribution.
The resident/model host remains provider-neutral. For a certified
response, its terminal Portal receipt carries semantic/scalar facts, the
replay locator and an exact detached native response pin, not a second
serialized copy of the replay or its source evidence. A custom/unproven
image chooses the explicit complete compatibility receipt; a failure
encoding certified facts does not fall back.

The Python compatibility envelope is a read-only mapping backed by that
pin. Reading either payload member explicitly materializes only that
member; constructing, passing, accepting and publishing an ordinary
native response does not. No callback, fd, stream or mutable borrow is
stored in the detached receipt. An authored message transformation loses
its native response authority as before. Native endpoint acceptance
checks exact replay identity and does not run the Python replay repair
pass on the already certified result.

The existing native Interactions contract admits missing/null function
arguments as an empty object. Its former Python acceptance pass added
the object and retained the original ordered evidence; the shape now
does that repair on its own only when needed. This preserves the
previous accepted native result (the bare portable codec normalizes
missing arguments without source evidence and refuses explicit null).
These preexisting wire-boundary differences remain documented rather
than silently changing either reference policy.

This removes the replay-specific terminal round trip in addition to the
earlier native accepted-response publication. Python still receives
semantic facts for channel/tool Facades and other current compatibility
consumers. It is not yet a fully native TurnExecutor or a claim that
every terminal consumer is native.

## Worker-scope OpenSSL cleanup and final memory acceptance

Valgrind exposed that completion of a snapshot FF work receipt does not
retire libuv's process-wide worker. The snapshot worker now releases
OpenSSL's thread-local RNG/error/provider resources on that same worker at
the physical callback boundary, before returning the work item to the pool.
The explicit Writer-owned EVP digest and global OpenSSL library are
not torn down by this scope. No lifecycle transition or IO receipt
semantics change. See [OpenSSL thread cleanup](https://docs.openssl.org/3.5/man3/OPENSSL_init_crypto/).

End-to-end acceptance includes Memcheck with native standalone drivers
and a real isolated native resident/tool round; do not confuse reachable
library caches, independently reproduced third-party import losses and
actual native-owned loss. Record unsuppressed results and any precise
baseline evidence rather than silently excluding an error.

## Follow-up: detached terminal semantic facts and exact call locators

The certified native terminal now also omits complete semantic parts
from the Portal JSON facts. It carries a typed terminal receipt:
part count, UTF-8 extents for answer and reasoning, and ordered exact call IDs with
native part positions, all against the same immutable response pin
as the replay locator. The sealed immutable pin already proves the generic IR
schema; its terminal facts do not revalidate the same native value.
The common IR exposes explicit full-parts and
single-call reads. A single-call read checks its part position and
call identity before converting the value. Neither an accepted-call
inventory nor a boolean/text query requires a complete Python
assistant message.

On the ordinary native turn, the accepted batch retains the detached
native call sequence instead of a copied Python list of all arguments.
The generated FF TurnProgram continues to own order/admission;
the native effect edge validates the next call ID before reading the
addressed argument object for the Python tool Facade. Actual Facade/
channel reads are cached per call within that immutable value view.
Full parts are available only to explicit compatibility readers
(including an authored transformation or a debug/serialization path).
The portable budget fingerprint reads the exact detached semantic
value when necessary rather than hashing a lazy view identity.
No new parallel turn-lifecycle state machine is introduced.

The model image ABI remains 13; the common IR/host extension adds the
terminal facts and member-read entrypoints. Older unproven/complete
terminal receipts retain their explicit compatibility contract.
Native terminal/standard tool rounds prove no full parts or replay
materialization, and the tool round reads exactly its addressed call.

Remaining TurnExecutor effects still include Python-owned tool
result/context assembly and orchestration, failure/finalization behavior,
resident bootstrap/management, prompt composition, compact business
planning and model-specific strategies. Those are distinct from the
deliberately retained Python tool decorators and sidecar RPC boundary.

## Follow-up: accepted native batch pin into the FF schedule

A shape-certified terminal batch now transfers its exact detached native
response pin in the Accept receipt, plus the existing local batch/text
handles. The Portal converter derives the ordered call identities from
that immutable C++ value, not a Python list copied from the terminal
summary. The existing generated TurnProgram remains the sole schedule
and lifecycle authority. A malformed native capsule becomes an explicit
uncertain schema fault on the pending effect; it cannot launch an Invoke
or trigger a second acceptance. The same ordered-call and matching-result
checks apply to both receipt representations.

Bootstrap selects the declared native-batch-pin capability. Older images
and explicitly authored compatibility responses retain the prior
ordered-ID DTO, selected before transfer; native rejection is not
retried with that alternative. The receipt does not carry tool arguments
or allocate a second Python assistant message. The addressed Facade
still reads the one exact call and authors the plugin result.

## Follow-up: accepted-batch tool context publication

After the complete native tool-result batch, the tool Facade supplies only
its authored context bodies (content, semantic kind, metadata, artifact
IDs) grouped by the accepted call order and the exact native response pin.
Native history validates the latest accepted assistant identity, ordered
call names/IDs and matching committed result order before constructing
user-role context records. It owns each `tool-context:<call>:<ordinal>`
identity, source metadata and structured artifact reference. Authored
source fields cannot override the accepted call, and no handler can
choose system or developer authority. The existing native context
prepare/publication relation is reused, including identical retry,
conflict refusal and reference validation; no new lifecycle machine is
introduced.

The reducer reserves call positions and feeds typed messages into the
existing reserved context mutation without a second message vector or
copying body text merely to test whitespace. Only the authored metadata
needs JSON conversion. The portable/compatibility route is selected
before transfer if the optional native publisher is unavailable; a
native refusal never retries through Python. Python still owns plugin
context authorship and the cross-plugin background-handoff bookkeeping.

## Follow-up: resident semantic checkpoint validation and rendering

A native resident selects the declared `COMPACT_CHECKPOINT_ENABLED`
policy at Bootstrap. The versioned stateless Portal validator owns the
semantic checkpoint JSON boundary, wrapper/trailing-comma repair,
exact structure/schema/host validation, retained snapshot ID selection
and complete continuity rendering. It reuses the bounded finite UTF-8
IR JSON scanner; it does not deserialize through Python before checking
the shape. Ordinary valid JSON uses an input view without allocating a
repair buffer. Only an actual comma repair builds a reserved buffer.
Invalid shape/source/version receipts are explicit and never retried
through the portable implementation. The native numeric/Unicode/document
bounds remain the common IR contract, not a promise to preserve every
unbounded or non-finite value admitted by a generic Python JSON decoder.

The validator returns detached core payload, rendered continuity and
selected source references. The cold durable `L2Entry` owner and
approved-memory proposal normalization remain the existing Python
contract, including all proposal diagnostics. Native host configuration
selects this route before any compaction; the portable host and sidecar
implementation remain unchanged. The existing compaction-run lifecycle
and capture/commit owners are not replaced by a second state machine.

## Follow-up: frozen compact L span proof

Compact capture now reads only the selected physical L range, not the
unselected R records. It computes the existing diagnostic stamp once
from that capture and binds it, the exact cut and owner identity to a
native detached immutable span proof. The ordinary validation/commit
checks consume that pin rather than reconstructing Python messages and
rehashing their representations. An unchanged sealed base pin proves
its whole selected prefix without inspecting the content. When the
intra-turn boundary's base is replaced by R-side growth, the native
owner compares the exact selected typed prefix with ordered replay and
metadata values, distinguishing integer/float/bool and signed zero. It
never reads unselected R payloads or falls back after native refusal.
The portable diagnostic stamp now includes instruction scope, which was
previously omitted, so changing a same-ID instruction's authority is
also a stale fence on either backend.

The existing Jacquard compact/cut lifecycle and its ownership
reservations are unchanged. Terminal retirement/reset releases the
proof as well as the captured Python compatibility values; an explicit
external snapshot may retain its own immutable pin. Initial semantic
compact source construction and physical install still use compatibility
record views; segmented active storage and native source/installation
ownership are distinct follow-up work, not hidden by this proof.

## Scheduled presentation and tool follow-up ownership

A completed, shape-certified assistant response remains sealed between
Accept and presentation. Accept validates the outstanding draft and moves
the pin into the FF turn program. The scheduled channel operation reads
the answer from that pin. The decorated tool Facade reads its addressed
call, and the existing execution and sidecar contracts supply the result.

Endpoint selection can reuse the previous model on a tool follow-up.
The request metadata carries that preference as an owner hint. The
selected endpoint codec still owns the provider body. The classified
terminal observation carries a boolean alongside the answer byte extent
and call locators, so response-mode inference can distinguish whitespace
after tools without reading the text. Earlier receipt versions retain
their existing text access.

## Foreground native loop and channel admission

A native CLI image declaring foreground support runs the resident FF/libuv
executor on the process main thread. Python channel and business effects run
on one dedicated asyncio thread. Embedded and temporary sessions retain their
own worker. The foreground grant is single-use. A startup failure before
the grant withdraws it, and the session joins only after the loop returns.
The one-shot startup rendezvous moves an owning FF task through a single
atomic admission credit. The foreground owner alone reduces the generated
lifecycle. Concurrent external joiners consume one physical join capability
and observe the same immutable drain after publication. Neither startup
handoff nor join uses a business mutex or condition variable; the cold
process-boundary wait remains explicit.

The target is one bounded ingress mailbox per resident. Every channel submits
the same owned envelope through its adapter. Producers receive an explicit
admission outcome. The resident alone consumes arrivals and drives the
existing turn schedule. Completion and shutdown capacity must remain available
when user ingress is full. A temporary resident keeps its own mailbox.
The user identity relation is now owned by the resident FF lane. A user
admission has two explicit outcomes: bounded command submission, then
the owner-local duplicate/full/closed/queued decision. The actual Python
channel dispatch and temporary resident await its typed mailbox receipt;
older synchronous callers retain a blocking boundary adapter. Refusal
does not advance the owner retry epoch, because it freed no user credit.
The route stays registered until its exact admission result is known.
Timer admission and cancellation now also have asynchronous C++ command
and receipt contracts, with separate reserved queue capacity; only the
resident owner changes the deadline identity table, cancellation flag or
generated transfer phase. A schedule accepted by FF but not yet admitted
has no physical timer receipt obligation. Legacy synchronous schedule and
cancel methods remain explicit external adapters for the existing timer
Facade. No mutex remains in the resident turn/deadline business reducer.


Python-compatible interjection takes the eligible FIFO prefix at the existing
tool-loop boundary. A cross-scope input retains its source and the active turn
keeps its opening delivery authority. Acknowledgement consumes the prefix
after durable acceptance, including recovery of an already-applied message.
A rejected head and its successors stay in order. The CLI installs its signal
wakeup descriptor before starting the effect owner. Stop and diagnostic
signals reach that owner even during restore, and callbacks can still settle
while the foreground resident drains.

Attached channel endpoints using the standard queue contract offer normalized
ingress from the effect thread directly to the resident FF mailbox. The event
owner holds the payload behind the admission reference. Full capacity retains
the compiled event in the existing channel FIFO. Later inputs join its tail.
Foreign-thread callbacks, endpoint replacements with a backlog and providers
with custom polling preserve their producer queues and bounded source scans.
Delivery receipts and other extension sources still use source discovery.
An observed model submission interrupted before draft publication records
cancellation after its stream has joined. Shutdown preserves an uncertain
extent if the owner lacks that evidence.

## Interjection publication at the native L1 table

The FF effect names its eligible FIFO prefix. The channel owner resolves
those references to the original user inputs and receipt timestamps.
The native L1 table constructs the single message, records source metadata
and publishes through its existing prepared mutation. Ordinary text crosses
as typed string fields. Multipart messages use the lossless IR reader.
The batch ID matches existing Python-authored journals, including escaped
and non-ASCII source IDs. Replaying the same sources compares their content
and reuses the original publication timestamp. A conflicting identity
refuses the preparation.

The effect acknowledges the prefix after publication. A post-publication
observer or secondary delivery fault retains its diagnostic. Older extension
images and whole-turn observers select the existing compatibility operation
before preparation. Channel normalization, route handles and notifications
still belong to the channel/effects owner.

## Opening admission at the native L1 table

The turn executor submits the original user input, turn metadata, optional
conversation timestamp and selected effort update to Memory. The native
owner constructs the initial user message, seals revision zero, and prepares
an append through the existing TurnPublication contract. Plain text crosses
as typed fields. Rich authored messages use the lossless message IR reader.
A missing user message opens an empty active turn. A recovery turn created
by the Bunshin session uses the same admission operation.

An active turn ID acknowledges a retry before Python encodes the input.
Closed IDs refuse admission. Reference validators run before publication.
If a change observer fails after publication, Memory preserves conversation
tracking, reports the committed failure and permits an idempotent retry.
Summary seeds, whole-turn observers and extension images without the opening
capability use the existing materializing operation. Explicit readers can
still request an L1TurnIR. The endpoint effort selection and channel input
identity remain authored facts at this boundary.

## Frozen instructions across preflight and generation

History seals the epoch's system/developer instructions once at first
publication. Detached table candidates share the immutable epoch value.
The table's budget batch retains the authored metadata. Its wire batch
retains provider-facing metadata and strips recognized local fields.
The same batch serves both readers when there is nothing to strip.
A token check rejects reads against a replaced epoch. An already
acquired batch stays alive for its request after replacement.

The resident prompt recipe binds these handles to the exact tuple supplied
by history. Preflight and Generate still evaluate their current dynamic
input. Both budget measurement and frozen-left synchronization can consume
the sealed instructions through the existing native batch interface.
Simple complete, persistent text instructions carry an admission fact
computed at freeze time. Other cases retain the ordinary route checks.
A host using an older history image can still supply instruction JSON.

For a warm epoch, the native context planner edits the surrounding ledger
with a placeholder at the stable field's original position. An unchanged
ledger and empty additions produce a typed unchanged result. A changed
ledger restores the exact frozen field before detached publication.
Scoped-instruction submission remains a Generate-time decision.

## Frozen execution definitions and channel interjection projection

Bootstrap seals the execution manifest's sorted direct tool contracts into
a typed native batch. Its Python compatibility tuple carries the same
definitions. The model host can use the batch while the request retains
that exact tuple. Replacing or clearing tools revokes the association.
The ordinary shape-facing request ABI still owns a vector of definitions.
The host copies the sealed definitions into that vector locally. An inline
override uses the existing request envelope.

The budget owner retains the measured size of its last frozen batch.
Usage boundaries hold the batch and can match by identity. Independently
authored equal definitions still match by value. A conflicting inline
schema and frozen handle is a request error.

The active and settled history projections omit the local
`interjection_sources` member from model input. The raw message retains
its ordered sources for conversation persistence and delivery. A tool
follow-up containing a merged user interjection can use the same native
R projection and frozen definitions as its opening request.

## Bounded channel admission on the FF owner

An admitted user occupies one pending slot from producer submission through
the FF queue and the ready FIFO. Opening a turn or acknowledging an
interjection prefix returns that capacity. The active chat retains its
identity for duplicate detection. Producers serialize the identity claim
through actual FF transfer so a failed offer can be retried. Only the owner
accesses the ready FIFO. Registered submissions carry an owned message ID
and a numeric route reference in the FF task. The owner restores the route
reference used by existing effects.

Channel ingress can offer a normalized user envelope directly on its owning
thread. On a full offer, the source mailbox retains that same envelope and
queues later arrivals behind it. Provider polling, non-user events and
alternate ingress callbacks retain their source contracts. A native owner
scan or dispatch returns a typed receipt to the Portal adapter. Python
still holds the channel body, reply authority and effect callbacks. During
interjection the effect owner still resolves the native prefix against
those held inputs before publishing the merged L1 message.

## Native ownership of queued interjection bodies

During an active chat, a normalized, nonempty channel user message crosses
Portal at admission. The immutable native record contains the event ID,
source timestamp and the authored message. Its compact text form keeps
the IR ID, text and metadata. Multipart input uses the lossless IR codec.
The FF task carries a reference to this record and the numeric channel
route. The Python owner retains the reply binding, the event header and a
handle for a cold read. A refused enqueue releases the tentative route.

FF decides the ordered prefix. A typed effect can carry one detached
snapshot and the routes for its members. At L1 preparation the native
table checks the opening turn and consumes the requested leading count.
Inline compatibility members fill their original positions in a mixed
prefix. Preparation, durable publication, prefix acknowledgement and
cross-scope notifications retain their existing order. An authored schema
error is reported when the offending input reaches publication.

A pending input can open the next turn. Its Python opening context then
reads the native body once with the captured route. A history observer
requiring portable publication can also request a cold read. Raw
provider values, empty inputs and older native images use the existing
envelope contract. Ordinary idle opening still uses the Python business
context to select effort, bind history and supply the prompt compiler.

## Opening a turn from registered channel input

An image declaring `HISTORY_REGISTERED_OPENING_ENABLED` accepts a registered
body at L1 opening. Idle arrivals and inputs queued behind another chat share
the same admission contract. Plain input carries its authored semantic kind
alongside the message ID, text and metadata. The immutable record also owns
the event ID and source timestamp. FF retains FIFO and reply-route ownership
rules when an input becomes an interjection or opens its own turn.

L1 checks the event ID before accepting the handle, including on replay.
The table reads the original body and applies conversation tracking and the
selected effort update to its own message. A failed preparation leaves the
record available for retry. Preflight and compaction check the current L1
owner for an already-open external turn before reading any input.

Python context and delivery callbacks still receive an ordinary frozen
`EventEnvelope`. Its event header is immediately available. A callback
that asks for the payload resolves the authored IR once on successful read.
Legacy memory owners, compact summary seeds and whole-record observers
retain their portable input. ABI-v2 images without the opening capability
use their existing admission contract. Model effort selection, dynamic prompt
contributors and channel delivery callbacks remain facade-owned.

## Model effort at L1 admission

On an image with `HISTORY_EFFORT_ENABLED`, the configured endpoint supplies
its binding, allowed root settings and allowed transitions into the requested
setting. L1 uses those facts to read its own newest matching pin, identify
updates that survived compaction and stamp the opening turn. The optional
update to the user message and the turn metadata share one publication.
A refused or abandoned preparation leaves both unchanged. Endpoint aliases
use the same configuration as replay. The portable owner and earlier ABI-v2
images continue to use the Python effort planner.

Closed turns record whether their metadata or messages can supply evidence.
A query can skip ordinary closed bodies and inspects the current published
draft of an active turn. Restore and compaction rebuild these flags from the
retained records. A compact seed provides the prior settings; admission
assigns the current history epoch. A cold status read can request the
selected pin through the typed history reader. Dynamic prompt contributors,
endpoint configuration and channel delivery callbacks still run in Python.

## Generation settings, scoped instructions and resident stop

The native history table exposes two facts for an active record: presence of
an effort pin and presence of legacy runtime instruction sources. Preflight,
generation and compaction use the exact record token to resolve the root
effort for the configured endpoint and epoch. The result is an optional level.
An unsupported level leaves the turn snapshot in force. A stale record token
raises the history owner's stale error. A caller requesting the full metadata
can still load the immutable original record's metadata after replacement
or destruction of the table. Keeping this view alive retains only its
selected record.

On images declaring `HISTORY_SCOPED_PROMPT_ENABLED`, adding a turn-scoped
reminder preserves the current prompt state in the same revision-checked
L1 publication. A missing state becomes the empty object used by portable
history. Retries preserve the existing revision and reject an identity
reused with different content. Earlier images and full-record observers can
still receive the portable publication. Endpoint selection, request hooks
and prompt extensions keep their existing facade contracts.

A resident reduction takes one stop observation for draining timers, owner
work and closing its FF executor. If a stop arrives later during that
reduction, the queued stop tick performs the drain. A libuv loop-close error
adds an unresolved transport fault to the drain report.

## Pre-upgrade dated instructions

When resident prompt assembly has no modern frozen preamble, L1 can select
the newest nonempty dated prefix for its incarnation and left generation.
A count of potential source records follows detached append, replacement,
compact retention and restore. A history without date pins answers immediately.
Ordinary messages and tool results are never decoded to find a date pin.

Canonical stored text instructions stay in the table through prompt planning.
A token identifies the selected record and the native planner verifies it at
use. A competing replacement returns a stale outcome before publication.
Sparse or otherwise noncanonical persisted instructions use the existing
message decoder for just the selected prefix. Borrowed prompts and explicit
control reads can request the portable instructions. Earlier ABI-v2 modules
use the existing portable search. The normal epoch freeze and compact
retirement rules continue to govern the installed prefix.

## Conversation tracking across compact and restore

After installing a compact seed, the history table answers one membership
request for the turns and message IDs in the conversation timestamp cache.
A turn survives tracking only if it has a visible message. A timestamp
survives only if its exact turn and message pair is visible. The table reads
the current round's visible prefix and draft, including replacements. An
empty cache requires no table access. Python and older extensions use the
same membership contract and read only the candidate turns.

The timestamp cache still belongs to the streaming facade. Repeated fragments
reuse the first timestamp. Restore rebuilds tracked turn IDs from validated
input and clears the process-local timestamps. Saved cut validation reads
the repaired frozen prefix. Reinstalling the cut needs the total turn count
and, for an intra-turn cut, its one boundary record. A failure in post-commit
membership preserves the prior cache, the published generation, and the
diagnostic. Other post-commit cleanup still runs.

## Compact resource references

The native table returns ordered, distinct tool result IDs before and after
compact publication. Retained references from the summary follow the results
of their own turn in history order. This reads physical history, including
tool results excluded from prompt projection. Settled records index result
and artifact part positions when prepared. Active records include the current
round. Artifact IDs are trimmed using the same Unicode whitespace as Python;
unavailable handles take no lease. Core still asks the artifact service to
refresh each surviving handle. A failed refresh records the error and leaves
the committed compact in place.

Older retained-result fields sometimes used Python iteration and string
conversion on frozen JSON. Only those fields cross with their insertion
offset. History facades without the native reader use the existing record
view.

## Initial snapshot ownership

On first attachment the native history owner captures the file references for
a fresh snapshot scope. Settled turns without reference fields contribute
nothing. The active turn contributes its visible prefix and current draft.
The capture retains physical record order and the native table epoch. The
snapshot store validates the capture, checks that the epoch is still current,
and then subscribes and takes ownership of the same references. An invalid or
stale capture leaves the history available for another bind.

The native snapshot ledger consumes canonical pins through its batch
validation and transfer operations. Legacy metadata that needs Python
coercion identifies only the affected records. A Python snapshot ledger
attached to native history consumes explicit reference values and subscribes
to the same replacement notifications. Older extensions keep their existing
history view.

## Opening a compact run over a frozen native prefix

The history table captures the selected L prefix in one owner read. Each
selected record pins its sealed messages and captures the header as it stood
at the cut, including the active draft revision. A detached receipt can
supply ordered message IDs or the original public tuple of turns after the
session exits. The first tuple read decodes just those records. Table
validation and installation still run on the history owner.

The mixed-source contract computes the legacy SHA-256 stamp inside the
table for complete single-part text with default scope and region.
The CPython adapter supplies its Unicode printability table. C++ quotes
strings, retains mapping order and renders nested metadata with the
portable tuple and mapping spellings. Floats, replay envelopes, other
part types and nondefault message shapes request the portable digest
of only the selected message.

A live Python turn contributes its existing view and physical token.
The facade retains just that alias, including a captured active prefix.
The table gives each missing digest a fixed position in an immutable
draft. Completing the draft checks the owner, digest count and spelling
and issues a fence over the original native body. Failure leaves the
compact lane available for retry. Older images keep their existing
text-only receipt and portable capture contracts.

The owner also records the native-window flag and distinct replay
bindings during capture. Strategy selection reads these facts and the
ordered ID tuple. A caller that explicitly reads the full turn tuple or
the replay message bodies can still materialize the compatibility view.

Compact capture records the positions of messages carrying result references
during the existing frozen-stamp traversal. The reference reader visits these
positions inside the immutable cut. It preserves metadata order, the first
typed tool result and the semantic checkpoint's authored-instruction filter.
Old iterable metadata can select the transcript reader. Cold semantic source
construction and the public transcript view can still read all of L.

An eligible anchor retains its native settled batches and any complete active
batch inside its boundary. Coverage uses role-filtered IDs from the native
pins. The selected settled history supplies only the messages following the
anchor. Adding a summary instruction or repair preserves the batch handles.
Before ABI 45, an anchor ending inside an active batch materialized the selected
part of that batch while preserving settled pins. ABI 45 replaces that
compatibility path with native range selection as described below. Endpoint admission continues to check
model hooks, provider-specific wire policy and replay bindings.

Canonical Responses compact projects the frozen cut with its captured
instructions and constructs the successor from the live physical suffix.
This also applies when the selected cut extends into an active turn. The
native frozen projection retains raw and wire batch pins; unsupported or
explicit compatibility reads can still materialize selected turns.

On the direct owned Responses compact route, the successor projection is
now constructed, budget-measured and counted on the model lane from the
retained Describe projection. The unchanged semantic spans do not pass
back through Python. Authored hooks and changed external policy remain
explicit preparation effects; a native refusal never triggers a portable
retry. See the measured parity and ownership evidence in
[MIGRATION_VERIFICATION.md](MIGRATION_VERIFICATION.md).

## Follow-up: exact native model-switch advice

The control compiler now reuses the native settled memory pack and its
closed epoch, unfiltered selection and detached replay/effort facts for
admitted read-only model-switch advice. Separate bounded budget recipe
identities preserve frozen L while checking the fixed-only capacity.
Incompatible replay can require a compact without attempting generation
or rereading the frozen transcript. Unsupported scoped/active records,
anchored continuity, noncanonical projections and explicit Python model
hooks still have their original compatibility reader. See
[MIGRATION_VERIFICATION.md](MIGRATION_VERIFICATION.md).

## Follow-up: physical R immutable message leaves

The physical L1 turn owns a detached `MessageSeries` of exact sealed IR
leaves rather than a second contiguous vector rebuilt at every publication.
Tool result and user/tool/prompt context append share whole preceding
leaves and seal only newly authored messages. The live round snapshot pins
the immutable prefix and seals the current draft once for its revision.
Advancing the round transfers those leaves into the new base. Metadata-only
publication, no-op and exact rollback preserve the series identity.
Preparing a new record still checks the same protocol, reference ownership
and Jacquard publication guards; publication remains non-allocating.

A partial boundary in discard/compact reseals just the surviving fragment
of its leaf instead of retaining the removed prefix through a slice.
Unchanged complete leaves, including terminal closure's untouched prefix,
retain their exact native owners. A frozen submission/compact proof can
reuse shared leaf identity before comparing any changed suffix, and compact
wire projection consumes the original leaf ranges. Detached historical
proofs remain immutable after replacement or owner retirement. Compatibility
JSON and checkpoints encode the same ordered messages, without first
flattening the record.

The physical series' index is a compact immutable vector of leaf pins and
prefix ends, not a mutable alias of the previous record. Growing it copies
only these small descriptors; protocol/reference/visibility indexing still
scans the admitted messages. Model-facing active projection is still a
contiguous sealed batch, and interruption which rewrites semantic parts
remains a separate transformation. No native model/IR shared-library ABI
or Python tool facade changed. See measured parity and tail costs in
[MIGRATION_VERIFICATION.md](MIGRATION_VERIFICATION.md).

## Follow-up: sealed model-facing active R ranges

The active history projection now returns a distinct `ir::ActiveInput`
capsule. Each visible contiguous run of a physical message leaf is
normalized and sealed once, keyed by exact raw batch identity, selected
extent and first-visible-user region. Append-only record publication
transfers the prior projection-run evidence only for shared physical
leaves. A changed draft or visibility run is rebuilt independently;
the frozen L projection is not involved. Old detached receipts remain
valid after replacement.

The Portal request and budget converters distinguish active ranges from
legacy contiguous batches and detached compact inputs. `Request` carries
the active value after L (or the detached leading prefix) and before
newly authored messages. The retained count/generation seeds bind the
exact active seal used during measurement; a substituted, omitted or
extra active pin refuses before model admission. The left owner also
checks active IDs against frozen L. Retained count's cold leading
composition takes slices instead of flattening L and R.

The budget book retains immutable facts per active range separately from
the stable recipe. An appended range prepares only its own fingerprints
and size facts. Usage receipts retain exact ordered facts. Each model
shape caches the frozen leading projection and the encoded active
prefix as separate owning states: exact R hits and append-only R
extensions reuse the previous chunks, while an interior visibility or
payload change rebuilds R from the unchanged leading state. Inspection
and refused encoding never replace an admitted cache. Native compact
successor construction can concatenate the active ranges without
materializing their message values.

The shape image ABI moves from 16 to 17 (retaining the exception-mode
bit); IR shared-library soname 17 and model host soname 15 reflect the
request and seed layouts. The Python receipt shape remains compatible
because its native owner handle was already opaque. Older resident
images retain their explicit contiguous active-batch path. This does
not claim constant-time descriptor scans or that arbitrary changed
interior R content can preserve its old wire suffix without reencoding.
See [MIGRATION_VERIFICATION.md](MIGRATION_VERIFICATION.md).

## Native ownership of tool-loop finalization

An image declaring `TURN_FINALIZATION_OWNER_ENABLED` retains a generated
Jacquard ToolLoopMode alongside the resident TurnProgram. An exact matching
recorded tool result can advise finalization after result and context
publication. The mode is sticky for that turn, including through compaction
and subsequent results of its already-accepted batch. The scheduler drains
that batch and seals it under the original authority; it does not revoke a
published call because an earlier member requested termination.

Preflight, Generate and Accept receive the native mode. The Python business
Facade consumes it for request reminders and authored fallback text; it no
longer latches the state from its own result callback on the current image.
The portable scheduler and earlier images retain their prior behavior. The
native reducer rejects any further accepted batch in finalization, including
one returned by a non-Portal effect port, as uncertain schema evidence. No
additional Invoke may follow. The generated relation and its guarded
TurnProgramSafety integration check sticky ownership and reject another
batch; the actual bridge tests exercise both typed and JSON notices,
continuing members, compaction, and maliciously inconsistent receipts.

The real loopback stagnation test now requests termination from the actual
native guard rather than assigning the flag at acceptance. It exposes the
preexisting root-instruction strategy limitation: Completion and Messages
request-local root instructions are still compatibility shape policies
chosen before submission. This does not constitute a failed-native retry.
The root-instruction encode and cache ownership remain a follow-up native
model-shape task.

## Request-local root instructions in native shape images

All four built-in HTTP shapes now encode request-scoped instructions from
the same semantic request, under the bound endpoint's explicit
`instructions` policy. Completion appends to the last leading system
message (or creates one before the chronological body); Messages appends a
system text block; Interactions appends to its system instruction string;
Responses retains its existing dedicated field. Count and compact retain
their own operation-specific wire contracts. No instruction writes to
canonical replay or mutates the sealed source.

Completion's wire projection now owns leading system and chronological
array lanes separately. A request-local seam can append to the pinned
system string or block inventory, retaining trailing whitespace exactly.
The array writer composes the head before the existing sealed body chunks
without reserializing either immutable history or active ranges. An
instruction update/removal only changes the request-specific seam and
does not replace the successful prefix cache. Empty and contiguous
requests retain the same portable wire behavior; a refused or unbound
policy never submits HTTP. Messages and Interactions extend their
existing independent system lanes. Provider cache effects are distinct
from this local byte reuse: a provider may invalidate its root prefix.

Image ABI 18 retains the exception-mode bit and host soname 16 rejects
mixed pre-feature hosts. IR soname 17 is unchanged. The Python route
compiler binds endpoint capability facts and selects earlier-image
compatibility before submission; it does not read native history to
assemble root instructions. Real Completion stagnation turns now produce
both accepted native response pins, including the finalization answer,
without routing the second generation through the compatibility codec.

## Native turn positions and round seal authority

A current image declaring `TURN_POSITION_OWNER_ENABLED` transfers the
exact next round at Preflight and the indexed generation attempt at
Generate. The shared Prompt/LLM Facade consumes those numbers rather
than incrementing its own round counter; the portable scheduler and
earlier images keep their existing independent counter. A generated
draft remains a local resource, bound to the exact round and handle,
not a second turn-program owner.

Every Invoke now carries a typed CallPosition: index inside the accepted
batch, its original extent, and the zero-based invocation sequence for
the entire native turn. The reducer advances index and sequence only on
the exact joined result. Its direct native port also rejects a result
whose call ID differs from the named member, reporting uncertain evidence
instead of advancing or repeating the effect. New position values are
validated before the addressed Python tool Facade reads its accepted call.
Local lists retain only the Python-authored resources necessary for
tool-context publication; the extent/next-index and log sequence come
from the scheduler, not a local list scan or counter. Current SealRound
carries the native batch handle or an explicit answer-round disposition.
The Facade validates the exact local resource and selects settlement from
that receipt, rather than from its own batch-open scheduling flag.

The guarded TurnProgramSafety composition tracks the remaining and
original accepted extents, the offered position and sequence, and the
joined invocation count. Generated Jacquard phase/mode are unchanged.
The historical embedded experiment adapter explicitly selects its old
JSON wire contract; the actual live Portal and live JSON notice contracts
both carry the new owner values.

## Native prompt surface placement and admitted L1 assembly

The current prompt-layout image declares `PROMPT_SURFACE_ENABLED`.
Normal fragment compilation returns both the exact ordered block layout
and its candidate/reminder surface in one typed Portal call. The C++
planner uses its already-resolved block IDs, titles and regions locally:
persona pinning, default-instruction eligibility, exclusion of historical
conversation and checklist facts, candidate keys, reminder tags and order
are no longer re-derived by the Python compiler. It does not resend the
native layout back through the facade to obtain the second receipt.
The special cold failure-prompt author retains its explicit layout path.

An admitted native active L1 record selects the internal typed
`PromptAssemblyContext.native_l1_surface` contract. The prompt compiler
then emits only a cold stable preamble candidate, or no duplicate
message list at all in a warmed epoch. User input, settled and active
history remain native-owned. Dynamic reference bodies and artifact
resolution are authored only for the actual context candidate once;
the portable intermediate user projection that TurnExecutor would
discard is never produced. Authored plugin content, projection of tool
names and rich artifact payload processing remain facade responsibilities.
Existing public/portable prompt construction and earlier images retain
their explicit full-output contract. The native table still consumes
authored candidates through its typed value boundary; diagnostic metadata
retains the existing shape.

## Native canonical text candidate identity

The native L1 context owner can consume canonical text candidate parts
and derive their semantic SHA-256 identity directly. The facade no longer
makes and transmits a second full JSON spelling of ordinary text
fragments. Native hashing preserves the exact portable JSON key order,
spacing, Unicode bytes and escaping, so existing context revisions and
deduplication identities do not change on upgrade. The typed boundary
recognizes only exact ordinary text parts; image data, rich annotations,
and noncanonical shapes retain their explicit authored semantic value.

The planner reuses one EVP digest context and bounded staging buffer
across candidates, streams ordinary byte spans directly, and scans
escapes with bounded SSE2 loads where available (scalar otherwise).
Invalid typed input or digest failures are reported instead of silently
switching identities. No new lifecycle state machine is introduced.

## Native prepared-round resource lifecycle

The current Portal image declares `ROUND_RESOURCE_OWNER_ENABLED`. The
resident effect facade creates one owner-loop-affine resource per
Generate. Jacquard generates Fresh → Generating → Ready → Accepting
and the one-shot Close transitions. Submission observation may repeat
during provider retries; joining the private iterator is a separate
monotonic fact. Deferred completion cannot precede an acknowledged join.
A cancellation is reported as applied only if Close retired a still
private generation with both submitted and joined evidence.

The effect facade retains the authored request, stream payload, projection
attempt and receipt callback. It neither mirrors the native phase flags
nor stores a second receipt solely to infer cancellation. The close
receipt claims projection cleanup exactly once; it cannot retire a
successor's draft. Portable and older images use the same resource port
with the portable owner. The native FF TurnProgram remains the scheduler;
the resource is a local lifecycle contract, not another turn schedule.

## Shape-owned generation policy (image ABI 19)

The live model host declares `MODEL_SHAPE_POLICY_ENABLED`. Current
images admit ordinary non-off efforts in Completion, Messages and
Interactions, including valid manual thinking budgets for Messages.
Cold endpoint compilation sends declared capability facts and explicit
sampling overrides, not the resolved model strategy. The shape images
interpret those facts and own exact-model OpenAI sampling defaults,
Messages' always-adaptive Opus 5.5 behavior, and suppression of forced
tool choice during reasoning. The four images preserve the original
temperature/effort wire combinations, including the explicit OpenAI
`none` reasoning effort required when sampling without reasoning.

Interactions also consumes the bound full-replay store policy: full
continuation mode sends `store: false`. Before this change the native
converter always stored, even for a full-replay route. The previous
image is not admitted to that direct route. Invalid model policy is
refused before submission, not recovered by a second provider send.
Turn-scoped instruction/effort-update protocols, provider hooks,
OAuth and explicit cache marker dialects remain separately negotiated
capabilities. Model image ABI 19 and host soname 17 fence earlier images;
IR soname 17 is unchanged.

## Native network inactivity owner (image ABI 20)

The lower HTTP pool owns the real network inactivity deadline rather
than using libcurl's total request duration for LLM streams. Keepalive
bytes reset the native clock even when no semantic SSE event is emitted.
The explicit total mode remains available to generic HTTP callers.
Backpressure pause and resume are accounted for on the native owner
loop, while expiry preserves the real submission extent and goes
through the existing joined terminal protocol. This adds no business
state-machine topology; the generated pool's guarded handle-lifetime
model now includes its third base handle and an independent bounded
time/paused-transfer safety model.

Native shape generation, count and compact select inactivity mode.
The Python LLM HTTP compatibility codec transports the same explicitly
typed generic request policy, with no provider-specific logic in HTTP.
The outer wall-clock limit remains independent. The old tuple contract
retains total mode and does not silently claim inactivity support.

## Private presentation credit remains native over network activity

The private resident presentation path selects
`MODEL_FILTERED_PRESENTATION_POLL_ENABLED` before offering a poll.
Incomplete SSE frames, heartbeat events and other lower headless
Activity observations do not publish an empty Python receipt. The
same native host Pulling phase and consumer credit retain their
generation until a head, semantic update or joined terminal arrives.
Each retry is a non-inline FF continuation, permitting cancellation
and drain to interleave. The existing resource owner handles the
physical inactivity deadline, so Python no longer needs a wake per
network heartbeat for the private stream. The public/raw path remains
unchanged, and the old image retains its explicit prior contract.

## Shape-owned Messages scoped instructions (image ABI 21)

The direct Messages image consumes bound turn-scoped instruction and effort
update capabilities. It owns the ordered `clear_at` developer message and the
per-user `output_config` update, validates their predecessor and effort
contracts, and deduplicates the beta headers. The last retained prefix role
remains available to an appended R; no reconstruction of the prefix JSON is
required. A refusal still precedes HTTP submission.

The native history owner exposes separate ordinary and scope-preserving
projection receipts. Both use the same raw record pins; the ordinary view
continues excluding next-user instructions. A scope-preserving projection
retains a closed instruction and strips only proven local scoped-context
metadata from its wire pin. The current reminder's dynamic-region identity
also participates in the active projection cache key; old pins remain valid.
Switching the endpoint's scope capability does not mutate the other view or
its published selection token. Compact replay checks the scope admission
fact before treating the projected batch as scope-clean. Native direct
request assembly consumes the selected L and R handles without Python
materialization. Explicit provider cache-marker plans and custom hooks
remain separate compatibility contracts, not a fallback after submission.
Model image ABI 21, host soname 20 and prompt IR soname 18 fence these
contract changes.

## Shape-owned automatic cache affinity (image ABI 22)

Implicit cache policy no longer disqualifies the ordinary OpenAI and
OpenRouter endpoint families from native direct generation. The validated
turn snapshot binds a typed affinity kind (none, cache key, sticky session,
or both) and optional legacy profile. The model endpoint plan cache includes
that exact policy identity; different logical scopes reuse the same bound
shape generation. The shape synthesizes the same `pal-` SHA-256 affinity key
from the small canonical routing identity, without serializing the prompt.
Provider fields are emitted only by the shape converter. Count and compact
retain their existing operation-specific schemas.

Legacy cache-control fields on replay envelopes are removed before shape
validation and L sealing, at the exact protocol node positions used by the
portable cleaner. Tool arguments, schemas, and nested user data are not
traversed. The raw history pin is unchanged. The Python cache coordinator
retains attempt accounting for this slice without fabricating an encoded
payload or prefix estimate. Explicit/hybrid marker planners are still
separately admitted compatibility contracts. ABI 22 / host soname 21 fence
the new model options; IR soname 18 is unchanged.

## Immutable upload subranges (image ABI 23)

Native `UploadChunk` supports checked zero-copy subranges of the same
resident-owned backing allocation. An insertion manifest identifies an
exact source pin and byte coordinate; it rejects stale, unordered,
out-of-range and unsealed coordinates before emitting its result. The
result holds source subranges and inserted fragments, not rewritten
payload strings. This is provider-independent transport infrastructure
for subsequent shape-owned marker insertion, not a cache planner in HTTP.
The actual libcurl upload/reuse/cancellation loopback driver uses the
subrange/overlay contract with repeated multi-megabyte immutable bytes.
The shape image ABI 23 and host soname 22 fence the changed upload value
layout; prompt IR soname 18 remains unchanged.

## Native Responses explicit marker wire compiler (image ABI 24)

The Responses shape accepts a validated `cache_marker_policy` for explicit
chase-tail or hybrid fixed-anchor projection. The shape folds the same
chronological candidate rules as the portable planner: closed tool batches,
stable/first/active/continuity anchors, the bounded recent path inventory,
and the dynamic-region cut. Compaction windows reset candidate lineage;
restored preamble spans preserve their exact marker positions, whereas
replaced spans are invalidated. The continuity-start local fact survives
history normalization and participates in projection reuse equality.

On each new frozen segment, the shape records the structural block-closing
byte offsets while serializing canonical unmarked JSON. Selected old
locations reference the original exact chunk pins. A request-local overlay
inserts one shared marker fragment through checked byte subranges; the
canonical L is not rewritten. The mutable R is edited only at selected
content blocks. No recursive scans of tool schemas/arguments occur. Count
and compact do not emit generation marker controls. Wire affinity is
validated before provider admission. The production low-level shape wire
contract is now independently parity-tested; direct resident admission of
explicit/hybrid cache modes still requires the small native marker evidence
and keepalive/telemetry ownership contract. Completion and Messages marker
policies remain separate migration work. ABI 24 / host soname 23 fence the
new shape option; prompt IR soname 18 is unchanged.

## Native Chat marker wire compiler (image ABI 31)

Completion's native explicit/hybrid lower wire path now folds the portable
marker selection policy over the actual merged Chat rows. String and array
seams preserve immutable byte fragments and bounded marker sites across L
and active R extension. Root guidance is normalized at the correct seam;
the original frozen body is not rewritten. Native invalid configuration,
stale storage coordinates and malformed input refuse before submission.
This is the shape wire milestone; exact cache-prefix fingerprints, raw
diagnostic attribution for merged rows, and resident automatic admission
remain separate required work. The existing compatibility route remains
selected for those profiles until the complete evidence contract is met.

## Native Chat prefix evidence (image ABI 32 / host SO 31)

The Completion shape emits typed marker receipts with explicit Chat root
coordinates. Its prefix audit caches fixed-size digest states and bounded
marker snapshots across both L and pinned active R, with a separate key for
request guidance. The wire cache remains independent of guidance changes.
Raw span size accounting and normalized fingerprint accounting preserve the
portable planner's distinct estimate rules. The default Chat marker route
remains fenced until raw diagnostic attribution and resident accounting
are verified together.

## Native Chat raw wire diagnostic receipts (ABI 33 / host SO 32)

Chat's raw merged-row attribution, unit hashes, region component hashes and
ordered parameter hash now have a native owner. String seam group membership
can change without reading frozen text; array seams retain the first row
claim while attributing only appended blocks. Frozen diagnostic unit pins
are shared with later attempts, independently of the upload chunk pins.
The actual ABI exposes this capability separately from Responses. Native
provider-response evidence and resident automatic marker admission remain
the next required integration, not silently enabled by this milestone.

## Native Chat provider evidence and default marker route (ABI 34 / host SO 33)

The Chat shape now folds provider identity, usage (including explicit cache
write, partial counters and costs), and cache diagnostics into typed
provider receipts over JSON and the selective SSE parser. The bound native
marker generation policy is shape-specific and admission demands the
complete Chat evidence contract. Default API-key Chat explicit/hybrid
requests use the native L/active/R compiler, with no portable encode or
frozen-history materialization on the admitted route. The old-image and
explicit compatibility paths remain negotiated before submission.

## Anthropic stateful cache economics owner

The owner-loop economic book now defines the native state contract for
Anthropic anchor/frontier planning and exact admitted receipt settlement.
The four marker slots, regional target lookups, fingerprint rename,
epoch resets, accumulated credit, failure retention and stale/evicted
scope fencing are implemented and independently differential-tested. The
Jacquard topology and bounded TLC safety model cover authorization and
settlement identity; runtime numeric and span guards are separately
verified. The actual Anthropic shape still needs to supply the retained
native prefix/site index and consume this plan in its wire and lifecycle
path before default explicit admission is enabled.

## Anthropic native economic wire compiler

The loaded Anthropic shape now owns an opt-in economic projection purpose:
raw sorted-prefix SHA state, immutable retained span batches, root/system
boundaries, merged message block coordinates and exact immutable marker
sites. It consumes the native economic book directly, patches at most
four selected cache controls in the upload manifest and returns typed
plan/applied-site/context evidence. The separate raw count projection
does not replace or settle the generation ledger. The lower stream
admits the ticket on first pull and settles/discards at the physical
terminal or close, with current-ticket fencing for superseded calls.

This is not yet default explicit Anthropic admission: the production
request contract must pass the typed scope, use the same receipt for
acceptance-bound settlement, and preserve raw wire diagnostics, provider
usage/cache reporting, and existing upper lifecycle behavior without
materializing L/R. The raw canonical system suffix is still hashed when
binding a chronological SHA boundary; bounded probes avoid scanning
frozen chronological payload but do not imply constant cost for an
arbitrarily large system root.

## Anthropic accepted-response settlement fence

Physical HTTP/SSE completion now joins, but does not settle, the
economic ticket. The native Book's generated `Joined` phase admits
success only after an explicit acceptance close on the exact retained
shape stream. Rejection, cancellation, ordinary close and host drain
discard the pending ticket; a superseded/evicted ticket cannot earn
credit. The bounded joined stream drops provider body/parser/pending
observation buffers immediately. The host keeps the original bound SO
until close and exposes an explicit typed accept operation for both
ordinary and polled consumers.

Both contiguous and retained generation admissions carry the two
typed cache-scope strings without embedding them in the request IR.
This is the lower acceptance authority and thin Python binding, not
yet the default endpoint invoker route. The next stage must connect
the existing accepted-attempt outcome to the native close operation,
and carry economic/raw diagnostic/provider receipts without rebuilding
the request or maintaining a second Python economic book.

## Anthropic native provider reporting

The Anthropic decoder now owns the portable field-aware exclusive-cache
usage fold (all supported aliases, raw counter presence/order, partial
and final revisions, reasoning, cost and anomalies) over the actual JSON
and selective SSE token projection. The same fold is reused with the
explicit inclusive convention by the existing Responses/Chat shapes.
Provider identity and allowlisted cache diagnostics are captured before
semantic validation, including error and malformed-event receipts.
Successful terminal accounting is owned by the semantic response;
partial/failure evidence remains available to the attempt observer.
The native reporting convention is validated at the typed host boundary.

This supplies the provider-side evidence required for explicit
Anthropic activation. Raw request diagnostic units and the production
accepted-attempt connection to the economic owner are still outstanding.

## Anthropic raw wire diagnostics and typed host receipt

Explicit Anthropic generation now emits exact portable-equivalent raw
ordered diagnostic units and component/parameter hashes. The native
diagnostic projection uses the same row author as the upload compiler,
but retains only immutable wire-unit pins and rolling group SHA states.
An open row's last cacheable target has two bounded attribution branches
so a later merged non-cacheable block can claim the earlier target
without retaining or re-reading its text. The diagnostic cache is keyed
by root guidance independently of the upload cache. Changed guidance
requires a cold native diagnostic rebind (the ordered group hash places
it before the chronological body); it does not reseal unchanged upload
L. Warm prepares process only the new tail in each projection.

ABI 38 exposes the native economic plan and marker parent identities as
a bounded typed host receipt with an owning wire-description pin.
The Python facade validates the small receipt and can compare native
descriptions without exporting their unit sequence. The host does not
reconstruct provider payloads or maintain an economic ledger.
The remaining production work is to bind this receipt to the existing
attempt observer, explicit accepted-response close, scope retirement,
and keepalive behavior, then enable default Anthropic explicit routing.

## Anthropic accepted-attempt endpoint bridge

The production invoker's explicitly selected native route now binds
the cold economic policy and the typed turn/frontier admission scope
to the native generation owner. The existing attempt observer consumes
the bounded marker/track receipt and pinned wire description; it does
not run the Python encoder, planner, injector or track-success fold.
The joined stream transfers its exact lease-backed settlement authority
to the outer accepted-attempt boundary. Acceptance commits once;
deduplicated, rejected, abandoned and failing attempts discard. Raw
count shares the endpoint mount but does not acquire economic credit.

The portable Anthropic observer no longer credits a merely prepared
request before transport submission. Its accepted-success path is the
differential oracle for native settlement.

Automatic admission is still fenced. The native book must be retired
at the correct turn/profile lifecycle boundary, its authoritative
post-settlement observation exposed without a duplicate Python ledger,
and native keepalive material and compaction proof integrated before
enabling the default route.

## Anthropic native turn retirement and profile isolation

A cold, typed `RetireCacheTurn` operation now reaches the native host
through the shared Portal method table. On the FF owner it snapshots
the active and still-pinned retired service generations, fences new
admission/acceptance for that turn, and retires every matching logical
scope on each bound shape. The Anthropic Book uses its generated
`Retire` relation and the same age index as eviction. Explicit acceptance
of a retired turn is refused, not reported as credited; the existing
stream can still be ordinarily closed. Already admitted transport work
retains its ordinary cancellation/physical-join contract. A bounded
host turn tombstone prevents old input from recreating the scope after
endpoint replacement while retained. Failed retirement continuation
returns an explicit failure; the cold command is idempotent.

The cache profile generation is part of the cold mount identity even
when numeric economics do not change. The Python runtime invokes the
typed cold retirement port at its existing turn boundary. No prompt
body or Python economic ledger is involved. Native shape ABI 39 fences
the added service operation.

The last outstanding pieces of default explicit Anthropic admission
are the authoritative economic reporting snapshot and the exact
native keepalive carrier/compact proof. Keepalive is independent of a
closed turn's planning Book; it must not reopen the retired economic
scope or rematerialize a previous request.

## Anthropic authoritative economic observations

ABI 40 attaches a fixed-size ledger observation to prepared native
Anthropic evidence and to the exact accepted-close receipt. It contains
the two tracks' submitted state, token counts, accumulated credit and
native clock/sequence coordinates; there is no span or prompt payload.
An accepted-close receipt distinguishes a current credited ticket from
a superseded/evicted stale ticket. The stale receipt retains its
original identity but carries no observation of the newer scope.
Ordinary close still discards.

The endpoint observer binds only the latest exact receipt for a scope.
Its existing reporting snapshot projects the native values directly
without mutating its compatibility track ledger; rejected attempts
retain the prepare-time observation, and stale completions do not
replace the winner. The snapshot is historical as of its tagged
prepare/acceptance, not a live scope query. The observer marks a known
closed turn separately and reports unavailable native facts as null
instead of fabricating zeros. The clock witness is translated by age
at the edge rather than assuming that C++ and Python monotonic clocks
share an epoch. No new provider operation or hot-path RPC is needed.

The remaining explicit Anthropic default-route gate is the independent
native keepalive carrier and exact compaction-prefix proof.

## Anthropic native heartbeat wire carrier

The native shape now optionally builds the resident generation and
heartbeat manifests in one pass over the same authored wire. The generic
wire writer isolates the numeric budget field, Messages array endpoint
and optional transport streaming field; all other immutable upload
chunks are shared by the two manifests. Direct Anthropic changes the
output budget to zero, gateway changes it to one and appends exactly
the portable PING row. The heartbeat opens its own ordinary native
shape stream, uses total timeout and provider-only terminal evidence,
and never enters an economic Book or constructs an assistant response.

An explicit accepted Book receipt can publish a carrier only for the
latest authorized resident capture epoch. A new resident capture
invalidates the previous carrier, while unrelated nonresident
generation does not. Retiring the original turn does not retire the
independent carrier. A stale or rejected generation cannot publish
one; an exact drop invalidates even a prepared heartbeat before its
first pull. The shape retains the accepted original marked manifest
as native pins for the upcoming compact-prefix proof.

ABI 41 supplies the lower typed prepare/drop and keepalive completion
operations. This is intentionally not yet default endpoint activation:
the host must bind the offer to the exact current endpoint generation,
carry the independent lease through the cold keepalive port, and
prove/consume the compact claim against the retained native wire before
admitting the next generation. The existing Python affordability and
provider-renewal observer must consume only bounded evidence and never
reconstruct the native carrier.

### Exact host heartbeat offers

ABI 42 binds the native Anthropic carrier to a single resident host
token, the originating endpoint generation and exact shape ticket.
Only the latest authorized capture can publish an offer on acceptance.
A replacement mount, retirement, exact drop or new resident capture
revokes the host token; a prepared but unsubmitted heartbeat checks it
again on first pull. Nonresident generation and retiring a turn do not
revoke an unrelated offer. The heartbeat uses the ordinary native
stream and provider-only terminal evidence; no Book is reopened.

The cold keepalive scheduling/expiry policy and native compact-prefix
claim proof remain to be connected to the endpoint. The low-level host
token is an identity fence, not a wall-clock expiration mechanism.
Automatic explicit Anthropic admission stays fenced.

### Native Anthropic compact claim

ABI 43 separates the host cache scope (opaque token) from the shape
cache scope (exact ticket). The host consumes the current resident
offer before generation preparation, so no stale heartbeat or second
compact claim can submit with it. The shape consumes the accepted
carrier before preparing the new plan and verifies the actual new
marked boundary before opening HTTP. Refusal is not-submitted;
neither an old capability nor an unaccepted next carrier is restored.

The ordinary proof compares at most four selected paths, their final
physical TTLs, rolling raw prefix fingerprints and routing identity.
Equal canonical prefixes require no traversal of the old manifest.
Raw replay annotations or differing canonical fingerprints invoke a
cold native exact comparison of the old and new provider manifests.
The parser reads chunks directly without flattening them; normalization
removes only protocol controls and output-only parameters, never
nested tool/user data. No Python IR reconstruction is used.

The endpoint's affordability, expiration and renewal policy still
needs to pass this opaque capability through its cold driver. Explicit
Anthropic automatic route admission remains fenced until that bridge
and its end-to-end parity are verified.

### Default explicit Anthropic route and opaque resident carrier

The default direct route now admits the native Anthropic economic
owner only when the complete wire/usage/acceptance/retirement/ledger
and keepalive/compact-claim capabilities are available. The explicit
older-image compatibility route is selected before submission. The
supported native endpoint profile is unchanged by auxiliary Count or
a nonresident request.

The Python idle policy stores only the opaque accepted native token
for Messages, not a request or replayed provider JSON. The bound
keepalive program opens the existing carrier, transfers the stream
through FdLease, observes provider-only usage and identity, and closes
on every outcome. The cold affordability/expiry observer retains
the existing renewal rules; explicit clear, profile/credential
replacement, expiry and rejected renewal revoke the exact token.
A resident capture generation stamp also rejects a receipt returned
after a later clear. No Python request compiler or frozen history
materialization is needed for heartbeat.

A warm semantic compact may be transient history with the resident
logical scope. It presents the exact outstanding token in the
generation scope and consumes the upper claim only after native
prefix verification and before first pull. Rejection releases the
claim; an accepted transient compact cannot retain a new resident
anchor. The native host's identity fence and the upper scheduling
expiration remain separate checks.

### Gemini provider evidence (image ABI 44)

The Interactions decoder now uses the same field-aware inclusive-cache
accounting vocabulary as the other native shapes. Its selective SSE
DFA extracts only reportable root fields and the existing nested
interaction value; step text and semantic replay still follow the
generated interaction-step relation. The reporter admits monotonically
ordered provider evidence independently of semantic step transitions,
retains partial counters and safe diagnostics, and attaches the exact
last observation even when semantic parsing or transport settlement
fails. Cumulative raw-counter order, aliases, costs, anomaly
correction and partial-versus-terminal presence match the portable
observer. Nested/outer reporting identity remains distinct from the
semantic stream identity guard.

The complete typed provider evidence capability is required for
automatic Interactions admission; an older image is negotiated to
compatibility before submission, not used to silently drop facts.
ABI 44 / host soname 43 fences old shape images; no new state machine
or Python provider JSON traversal is introduced.

### Warm compact immutable history ranges (ABI 45)

Owner-issued complete L batches remain exact pins. A cut inside L or R
selects only the required immutable range; warm suffixes compose the
selected settled and active ranges in live order, using the original
message IDs as the coverage proof. The prompt-region overlay makes the
suffix dynamic without mutating or copying its semantic payload. Range
identity includes the region and effective metadata selection, so a cached
wire/budget projection cannot mistake an overlay for the original view.

The Portal contract distinguishes owner ranges from genuinely authored raw
and sanitized wire JSON. It validates coextensive semantic messages, rejects
invalid extents and duplicate IDs, and publishes the composed view as an
`ActiveInput`, not a second frozen L. Identical raw/wire compositions
share the same inventory. The existing native model lane can thus reuse
its independently published L and consume the ordered active input.

Compatibility materialization remains explicit for older images and
external metadata the native codec cannot admit. A separate native
terminal/replay receipt is now admitted through the pinned-message
range below, rather than forcing the whole selected suffix cold.
No new lifecycle machine or transition authority is introduced.

### Pinned warm range shells

When a cached anchor still contains a native terminal parts or replay
receipt outside the history table, the range composer accepts that exact
response pin plus the small authored message shell. Native validation
checks message identity, completion, role and replay binding/source
presence before admitting any body. Opaque compact output and sealed
marker/prefix slots use the existing typed compact pins; they never enter
Python JSON as full payloads. The normal history range path remains the
first choice and retains the original native table pin.

For an independently pinned response, the current native message batch
requires a native copy of the selected semantic body during seal. The
ordinary metadata-only raw/wire projection shares that one sealed body
and freezes a filtered metadata view, with a separate native copy only
when the wire metadata needs an explicitly different authored projection.
No Python body reader is needed. The capability gate preserves older
images before native admission.

Request construction no longer traverses sealed assistant parts merely
to reject unresolved artifacts: the native message seal already checks
that artifacts are user-only. Warm image admission uses a bounded native
boolean query for a response pin (older images retain the compatibility
reader). The native preview delta vocabulary cannot contain image parts.

### Native message slots in ordinary model requests (ABI 46)

The authored shell adapter is now shared by History and the model host.
Existing compact-only slot contracts remain accepted; a message slot can
also retain an exact terminal parts owner and an independent replay owner.
Portal transfers those owning values with the small authored envelope.
The FF-owned model lane decodes shells once, admits pinned semantic fields
straight into native IR, and seals the ordered suffix. It does not serialize
a native response back to JSON and parse it again. Existing native active or
frozen inputs remain separate owner pins; retained budget/count/generation
layout is unchanged. Compact output and sealed marker/prefix owners use the
same native decoder, with only the native copies required by current IR
batch sealing.

A standalone `NativeRightMessages` request now stays a right pin through
direct projection, without scanning the body to discover a compatibility
left. The older effective-message L path also accepts slotted native values;
it fingerprints the authored shell and live opaque owner identity rather
than materializing semantic bodies. Weak source identity remains the
compatibility cache proof; a dead source or a different owner conservatively
republishes L. Native table-backed L remains the preferred exact batch recipe.
The contract and generated left transition relation are unchanged.

Direct admission uses native image/reasoning facts for a terminal parts pin.
ABI 46 / host soname 45 fences the revised host slot DTOs and model images;
the IR soname is unchanged because the existing public IR signature is
preserved. Older images negotiate before using the new slot vocabulary.

### Detached diagnostic physical R

Preparing a model attempt captures the current physical suffix as a
detached typed diagnostic pin. It retains exact immutable message series
and copies only a selected mutable draft. Capturing the snapshot does not
encode messages, materialize Python history, or retain a borrow of the live
table. Advancing the cut, replacing the active record or clearing history
does not change the original diagnostic evidence.

The endpoint reads the pin only on decode failure, retaining the previous
bounded capture format. An unavailable diagnostic is explicitly marked
incomplete without replacing the original failure. The provider request
and cached anchor do not retain the diagnostic owner. Older extension
images and the portable history backend preserve the eager compatibility
snapshot. No shape image ABI or generated lifecycle relation changes.

### Native failed-generation response frame tail (ABI 47)

The FF-owned shape stream retains only accepted response payload frames,
not requests, headers, or credential material. SSE retention moves the
frame's existing string allocation after the DFA has consumed it. No
second JSON parse or Python frame conversion runs on the success path.
The retained capacity charge includes per-frame descriptors, is limited to
2 MiB, and has an independent 8,192-frame count limit. Oversized frames
retain an explicitly clipped bounded tail; eviction, clipping and original
raw byte extents remain distinct evidence. The non-stream JSON response
is retained only on failure, from its existing native body buffer.

After physical join, an error transfers a detached immutable frame tail in
its terminal receipt. A lower pull refusal can also detach the observed tail
without granting any physical join authority. Successful or cancelled attempts discard the capture
without exposing it to Python. The cold diagnostic sink reconstructs the
same private replayable frame format as the portable observer for admitted
UTF-8 JSON objects. Invalid, ambiguous or clipped bytes and unavailable
older-image receipts explicitly mark the result incomplete without hiding
the original failure or manufacturing an empty complete capture.
The diagnostic R pin remains separately request-owned. This is passive
evidence, not another lifecycle machine or tool execution authority.

The failure and error-completion DTOs changed, so model image ABI 47 and
host soname 46 fence old images. No generated Jacquard relation changed.

### Immutable native catalog presentation and alias projection

The generation compiler now supplies typed domain summaries and exact
authored alias/canonical identities to the native immutable discovery
catalog. New presentation-enabled images admit a single typed domain
authority, not a second opaque domain JSON representation. Scope names,
tool counts, alias membership and collision guards are checked against the
actual candidate generation before it can become visible.

The owner compiles the domain prompt suffix and normalized domain alias
lookup once. Prompt contributors receive only the authored presentation
string at generation construction; successive prompt assemblies do not
read, deserialize, or render the native domain directory again. Search
still normalizes the authored query at the existing facade, but resolves
the already-normalized domain against the native generation's exact alias
index. Explicit directory introspection receives detached typed rows.
The original opaque domain JSON contract remains available only on
older/explicit legacy catalog manifests.

Known tool references and unresolved canonical-reference redaction are
now native generation-owned value transforms. Ordinary reserved ASCII
canonical identities compile an exact word lookup, with the no-reference
fast path; arbitrary legacy spellings and replacement-produced prefixes
retain the exact ordered portable semantics. UTF-8 boundaries preserve
Python's different ASCII known-reference and Unicode unknown-reference
rules. The interpreter supplies its Unicode alphanumeric taxonomy at
the value-conversion boundary, not Python regex or a Python callback.
Unchanged text returns an explicit no-replacement receipt so the Python
authoring facade retains its original string. Changed text reuses
native scratch storage and crosses only as the final rendering.

This changes no tool permissions, decorated capability contract, sidecar
RPC, generation publication machine, model-image ABI, or fixed provider
tool face. Cold authored registry compilation and explicit earlier-image
compatibility remain separate. The capability is
`EXECUTION_CATALOG_PRESENTATION_ENABLED`.

### Lookup-only compatibility projection rebase

A post-commit rebase is now a lookup of an actually hosted compatibility
projection. It cannot create a lineage, re-resolve its endpoint or bind an
unrelated generation. An ordinary direct-native history compact with no
portable projection therefore returns before reading either L or R. A
previously hosted compatibility lineage retains its existing binding even
if the active endpoint has become unavailable.

The explicit compatibility rebuild reads its selected model seed once,
not a redundant raw L preceding that same selection. If the lineage has
no frozen R message identities, it does not read R at all. Existing
frozen wire ownership and the rebase failure-reporting contract remain
unchanged. The isolated observable demo also explicitly links OpenSSL
Crypto, required by the existing native stagnation digest.
