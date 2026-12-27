# Native HistoryRoot cut authority (first production seam)

The root's incarnation, cut position/ID/revision and left replacement
generation belong to one selected owner, not to a Python copy and a C++
copy. The native `CutAuthority` is a typed owner-local value authority.
It validates the expected stamp (CAS), monotonic promotion, installation
generation, reset and explicitly validated restore. A generated Jacquard
`HistoryCutTxn` owns Idle/Prepared; prepare reserves one ticket and moves
prepared metadata into the slot, publish/abort consume that exact ticket.
Read returns the previously committed stamp during preparation. Tickets
are not recycled. Foreign-thread calls refuse before touching mutable
state. The core business path returns typed status/receipts and compiles
with exceptions disabled in the standalone contract driver.

The Portal compatibility edge exposes `HistoryCut` with typed record
converters, not JSON messages or a second FF hop. The Python owner loop
constructs one instance per root. The native bootstrap can select this
actual implementation with `PAL_NATIVE_HISTORY_CUT_PILOT=1` when running
the native resident; an unavailable declared feature is an explicit
startup error. The legacy owner is still selected by the ordinary path
and explicit Python rollback. `MemoryService.borrow_context` propagates
the factory but creates a separate owner and private tail.

The same authority now admits unique compact-run IDs and owns their
Jacquard-generated `CompactRunPhase` (Running, Ready, Committed, Cancelled,
Failed), candidate identity and committed revision. A reserved install
names the exact READY run and candidate; generic cut installation without
a winner is refused. Cancellation/failure can win during preparation,
invalidating the install reservation without mutating the cut. Successful
publish consumes the reservation, commits the run, and advances the cut
in one owner-local non-allocating section. Reset cancels the active run,
clears the run archive and rolls the incarnation in one publication.
Terminal decisions cannot be reopened. The Portal capability
`HISTORY_RUN_ENABLED=1` is required together with `HISTORY_CUT_ENABLED=1`;
a cut-only older extension is explicitly incompatible with this pilot.

The existing HistoryRoot facade coordinates the selected physical L1
store, compact-run payload and actual closed-prefix/content/transport-receipt
guards. Phase, candidate ID, winner and committed revision are
read-only views of the selected owner; once retired a payload keeps an
immutable receipt and drops its owner reference and captured content. No native metadata operation pretends to
validate those external facts. A store mutation prepares and validates
before publication, checks reentrant changes and the final compact
guard, commits the already-reserved cut in the same non-awaiting section
before ownership listeners, and aborts the reservation if preparation
fails. Accepted submission receipts must match the actual closed prefix
through the proposed physical position, not just a count/forged target.
Compact installation and reset update cut and visible payload together.
A failed validator must not leave a partially changed cut.

### Native base-record table

With `PAL_NATIVE_HISTORY_PAYLOAD_PILOT=1` on the native resident, bootstrap
selects both the native cut/run owner and the native `TurnTable` for L1
base records. The table owns ordered typed turns, metadata and an immutable series of
sealed core IR message leaves. Ordinary appends retain whole prior leaves;
only new messages and changed partial boundaries receive new seals. Python does not keep a second owning list or
index of base turns: its compatibility adapter holds only weak immutable
views keyed by nonrecycled native record tokens. A caller retaining a view
observes consistent identity; after release, the next read materializes
from native truth. The native table also owns the live streaming round (below).
Continuity/visibility business effects remain Python; the base batch alone
does not imply that an open streaming draft has settled.

The compatibility boundary serializes canonical IR per turn; malformed,
lossy, duplicate and orphan/pending-on-closed records refuse explicitly.
Typed native consumers can pin the exact immutable message series without
JSON or Python; the existing frozen-left Lease projection may consume these
batches in the next tranche.

Each detached candidate has a generated `TurnPublication` machine
(Prepared→Published/Discarded) and captures the table epoch. An intervening
writer can publish first and invalidate older candidates; no global
reservation blocks legitimate R mutation. All parsing and list/map node
allocation happen in preparation; the no-callback native publish splices,
moves or swaps the prepared values, then consumes the candidate. Cut
publication and its run terminal decision still follow the payload publish
in the existing owner-loop seam, before ownership listeners. A failing
validator or final guard discards the candidate and aborts the cut.

Borrowed contexts, legacy transcript replacement and checkpoint restore
construct a fresh table of the same selected backend. They do not silently
change authority. The pilot requires the declared capability
`HISTORY_PAYLOAD_ENABLED=1`. Build it with
`PAL_NATIVE_BUILD_LIVE=ON -DPAL_NATIVE_BUILD_IR=ON` in CMake, or
`PAL_BUILD_NATIVE=1 PAL_BUILD_NATIVE_HISTORY_PAYLOAD=1` with pinned Lease
and the other native dependency roots for a wheel. The installed image needs
the companion core IR library; the Linux wheel resolves it relative to
the extension, not the build directory.

### Native streaming-round owner

The selected table owns every live round's draft and its stable base
batch. Jacquard `HistoryRoundPhase` defines Idle→Open (Start),
Open→Open (Update/Advance), and Open→Idle (Retire). Starting/advancing a
round validates the closed prefix and indexes its tool call IDs once;
subsequent fragments inspect only the changing assistant message and
that index. Every accepted fragment advances the visible record token,
turn revision and table epoch; an older detached candidate cannot
overwrite a newer streamed fragment. Replace/reset explicitly retire
rounds before splicing or swapping prepared record nodes. Generated
machine assignment is not assumed noexcept: replacement splices nodes
instead.

Python L1 no longer retains a round map when this backend is selected.
Compatibility snapshots reconstruct only on demand, with weak prefix and
message views preserving identity while callers hold them. The native
`project_messages` port returns the immutable base batch, prefix length,
optional current draft and revision without flattening the base.
`stream_assistant_value` accepts a sealed one-message batch with no
JSON/Python crossing. The existing Python ingress still serializes its
current fragment, and explicit flattened snapshots can allocate.
The new feature `HISTORY_ROUND_ENABLED=1` is required alongside the
payload capability; older base-only extensions fail explicitly.

This is native physical base and streaming-round ownership, not yet
production effective L/R visibility or wire projection. Compatibility
reads still materialize Python records and are deliberately measured;
the pilot is not default.
Model-service mounting and mmap persistence remain subsequent gates.
STL/Portal/CPython allocation failure and an exception-disabled integrated
extension remain separate design/build obligations; the prepared native
metadata publish itself does not allocate. No runtime lifecycle callback
runs inside the generated state machine.

## Verify

```sh
cmake --build build/native-model --target native_history_cut_driver -j1
ctest --test-dir build/native-model -R '^native_history_cut_test$'
python scripts/native/spec/check_history_cut.py \
  --jacquard <pinned-jacquard-source-root> --jar <approved-tla2tools.jar> \
  --output /tmp/pal-history-cut-formal
python scripts/native/spec/check_compact_run.py \
  --jacquard <pinned-jacquard-source-root> --jar <approved-tla2tools.jar> \
  --output /tmp/pal-compact-run-formal
python scripts/native/spec/check_turn_publication.py \
  --jacquard <pinned-jacquard-source-root> --jar <approved-tla2tools.jar> \
  --output /tmp/pal-turn-publication-formal
python scripts/native/spec/check_history_round.py \
  --jacquard <pinned-jacquard-source-root> --jar <approved-tla2tools.jar> \
  --output /tmp/pal-history-round-formal
cmake --build build/native-model --target native_turn_table_noexcept_driver -j1
ctest --test-dir build/native-model -R '^native_turn_table_test$'

# After building the private _pal_native_resident extension:
PAL_NATIVE_LIVE_DIR=<private-native-build> python -m pytest -q \
  tests/test_native_history_cut.py tests/test_native_turn_table.py tests/test_native_runtime_http.py
PAL_NATIVE_LIVE_DIR=<private-native-build> python -m pytest \
  -p tests.native_history_owner_plugin -q tests/test_history_root_authority.py \
  tests/test_history_listener_noexcept.py tests/test_v3_h02_graceful_recovery.py
```

The conformance plugin deliberately selects the native owner in existing
HistoryRoot tests. This is separate from the actual bootstrap test with
the pilot environment flag. The generated TLA models check the accepted
reservation/publication topology and bounded abstract version facts,
including required counterexamples from early-publish/overlapping-prepare
mutants. The compact-run checks compose both generated relations for a
single admitted run and an abstract left replacement, with negative tests
for early commit, terminal rewrite, duplicate READY and split publication.
Run-ID reuse across reset, candidate identity, deadlines and reentrant
validators are tested at the actual owner/store seam. Actual cut identity and Python L1 guard/effect correctness are
cross-boundary runtime obligations, not a claim made by the TLA topology.


For base-record conformance run the same existing tests with
`-p tests.native_history_payload_plugin`. The detached publication model
checks two overlapping candidates against one abstract version, with
mutants that remove CAS or reopen a discarded candidate. It does not prove
arbitrary guards, Python payload materialization or allocator failures.

On Linux compare the real Python compatibility edge, in separate
processes, with:

```sh
PYTHONPATH=<private-native-build>:src python scripts/native/history/benchmark_table.py
```

Use the results to gate the subsequent native projection path, not to
claim that moving base records by itself accelerates Python callers.


The round topology and draft-coherence model are generated/verified
against the pinned Jacquard relation. The early-update and
retire-without-closing mutants must produce the corresponding
counterexamples. Direct runtime tests verify closed-prefix guard checks,
stale mutation refusal, snapshot lifetime and no Python whole-turn read
during fragments. Run `native_round_benchmark` in the Release native
build to measure a small typed-fragment workload with two prefix sizes
without transport or Python overhead.


### Native settled projection source

Closed typed records can publish an immutable, visibility-filtered
`MessageBatch` cache using the exact current table record token. The
basic projection removes excluded and retired authored context and handles
only admitted ordinary message metadata; unsupported artifact/model
transforms explicitly refuse this derived source. The owning batch pin
does not borrow a mutable table record. Model-host recipes compare the
actual batch identities and only compile newly appended fragments; a
same-revision/same-length replacement cannot authorize stale content.
The live Portal path does not serialize a settled batch into Python JSON.
TLC guards cover stale source and false recipe ancestry; the
exception-disabled table/IR driver exercises actual value lifetime.

The optional `HISTORY_PROJECTION_FACTS_ENABLED` receipt publishes detached
capability facts with that same exact record token. The original six-field
ABI-v2 projection method remains unchanged. A warm read now borrows a read
Lease; only a cache miss acquires the write Lease and revalidates the token
before building. Native admission, image routing and window detection reuse
those facts rather than visiting settled semantic parts again. Old receipts
remain immutable after replacement.

### Compact-epoch preamble and tool success evidence

The table maintains two derived record indexes. A successful paired result
records the actual invocation alias (the target of `call_tool`, not the
wrapper). `has_successful_tool` reads counts under a scoped owner read Lease;
no message payload is traversed. Each prepared record contributes at most one
count per tool, and replace/restore/compact/reset retire the exact removed
record contributions. Draft assistant fragments cannot create tool results.
The index is reconstructed from durable L1 during cold restore, so no second
checkpoint authority or separate notebook can diverge.
Execution resolves follow-up aliases against the current role's dispatch table
and input schemas when building each generation. It pins the compiled guidance
and actual invocation alias for eligible receipts. Execution clips the business output first and marks
whether it appended a metadata object. L1 extends that object with
`next_tool_hints` or creates it, without scanning untrusted stdout. The
history owner checks the actual paired call, the result's success flag
and the already published success index while preparing the same tool
result candidate. It appends the guidance only if that alias has no
retained successful invocation; publication CAS prevents a stale
candidate from consuming or duplicating the hint. Failed, abandoned
and rolled-back candidates cannot establish a separate seen flag.
Retirement of the last supporting record, including native Compact
installation, restores eligibility. Older images retain an explicit
compatibility read and renderer. The optional `ToolHintPublicationPort`
keeps existing external memory-port signatures unchanged; no new
tool-dispatch authority is introduced. The generated TurnPublication relation is unchanged;
ToolHintPublicationSafety checks the guarded ledger effects.

`frozen_preamble` follows the root incarnation/left-generation epoch recorded
in L1 prompt-context metadata. Exact same-epoch mismatches refuse before a
candidate can publish. Native lookup may return only the already-held token
for a warm caller. The compact run's existing generated publication and round
relations are unchanged; their payload/index consistency is covered by
portable/native regressions, with no new handwritten state machine.

The generic native visibility receipt now contains exact message positions,
paired tool-result identities, and authored state-coverage proof values.
Settled record facts are prepared once with the owning record; read Lease
queries transfer only detached identities and proof values, while active
facts visit the base span and current draft without flattening. The facade
uses indexed immutable views. Detached or unsupported legacy ABI snapshots
retain a separately selected portable path. The compaction round guard now
reads exact native active-message state and paired tool protocol evidence,
including an incomplete/open draft and reconcile-required call IDs; it does
not infer closure from transport completion. L1 facade materialization for
full prompt and extension inputs remains explicit debt.

### Owner-issued settled selection

The optional `HISTORY_SELECTION_ENABLED` contract selects closed records
from their exact native table revision, excluding the current input's
already-settled duplicate. Each selected row contains its immutable wire
batch, detached visibility/admission facts, and an independent immutable raw
record pin. Noncanonical input normalization, artifacts or unsupported
extension metadata explicitly select the portable projection before operation
admission. Other typed refusals are not alternate-codec retries.

A selection receipt is keyed by the closed-record publication epoch and
normalized input identity. Active-only publication and streaming drafts do
not invalidate it. An unchanged receipt needs only a scoped read Lease and
returns no row data; cold selection builds the receipt on the owner. Settled
replacement, settlement and full replacement advance the closed epoch.
Reset/compact full replacement also drops the facade's obsolete memo; an
in-flight caller's detached pins remain valid independently of the table.
The cold selection also seals an ordered immutable batch series on the
table owner, with the exact message count and union of its already-computed
admission facts. The warm selection returns no new series; it reuses the
same detached owner-issued value. The model boundary can carry one series
pin rather than reconstruct the entire settled batch list. A continuity
seed, when needed, remains a separate leading value with its own raw/wire
representation. The series carries no table mutation authority.

The default admitted native-direct request consumes these batches without
constructing Python settled L1 messages. Indexed visibility supplies
membership/proof queries without payload reads; checklist reconstruction
reads only matching visible tool/fact messages. A real extension asking for
a raw record or projected messages can materialize that exact pinned value
explicitly. Root submission/cut suffix reads now request only the relevant
record range rather than materializing history before the cut. The remaining
Python R capture/cut proof, context contributors and some detached identity
processing are not native ownership yet.

The optional `HISTORY_CONTROL_SELECTION_ENABLED` read reuses that exact
selection for model-switch advice. It additionally requires the unfiltered
selection token, current closed epoch, no active records omitted (current
record count equals the selected count), and no visible next-user-scoped
instruction omitted by ordinary settled projection. The batch facts
record ordinary historical handoff evidence and nonempty unbound reasoning;
these are aggregated when the closed selection is built, not rescanned on
control reads. The standalone Compact seed uses the existing pinned seed
contract. Active/scoped history, noncanonical projections, anchored seed
placement and arbitrary Python model hooks explicitly retain compatibility
readers; no native authority refusal is retried. The fixed prompt compiler
can use the same native memory pack. The read-only switch budget path
consumes the native batch series, including incompatible replay bindings;
route incompatibility means a compact advisory, not a provider send or
ordinary generation admission. History and fixed-only advice use distinct
reserved budget recipe keys with an empty usage boundary. Warm advice thus
reuses immutable L facts without the fixed-only measure overwriting them. The `ControlSelectionSafety` bounded model
checks the derived token/epoch/count/scope guards against TurnPublication.

The closed epoch is derived from the existing Jacquard publication relation,
not a separate lifecycle machine. Record replacement/draft/reset, exact warm
receipt reuse, old pin lifetime after retirement and owner affinity are
covered by native and facade regressions. Reproduce the isolated selection
benchmark with `benchmark_selection.py` and the built extension on
`PYTHONPATH`; it is not a provider or whole-turn benchmark.

### Native R submission and cut planning

`HISTORY_SUBMISSION_ENABLED` selects the payload owner's submission proof
and promotable-position query. The ordinary transport admission path no
longer materializes a Python record or compares Python message tuples.
The table builds closed protocol boundary facts during its existing
canonical record decode/validation; streaming reanchoring extends the
derived index when the previous draft becomes base history. The already
frozen intra-turn prefix is not traversed for a new submission.
The suffix seek starts at the nearer list end, avoiding an L node scan in
the ordinary small-R case.

The owner first issues the complete-message candidate IDs in the physical
R range and its table epoch. The facade intersects them with the request
identity manifest; only relevant IDs cross back into the owner. The
capture refuses if publication or a draft update changed the candidate
epoch. The immutable proof pins the exact base spans (and a selected live
draft if necessary), root incarnation/cut identity/revision, physical
target, table identity and required submission IDs. No mutable record
reference or Lease escapes the read operation. Accepted receipt validation
compares the advancing physical extent against those pinned values:
unchanged native values take the identity path; replaced values compare
typed semantic fields, with mapping-order-independent and exact numeric
equality. Later R append/draft activity does not invalidate an unchanged
captured prefix. Changed payload, wrong extent, incomplete protocol,
foreign table/root or missing accepted IDs cannot authorize a cut.

The existing HistoryRoot owner-loop seam publishes the already validated
cut using its generated reservation relation, without a new lifecycle
machine or duplicate cut authority. The explicit promotion planner uses
the same derived protocol/complete-prefix facts. An authored budget
guard or compatibility boundary seal may still request the relevant
Python record range; compact/install/restore content remains cold work.
The old portable proof is selected on the Python owner or earlier optional
ABI only. Full proof message reads are explicit lazy compatibility
operations on detached pins. The native operation refusal is not retried
through Python. Prompt-specific active/R context authoring and model-host
R JSON input remain separate migration debt.

### Native active prompt projection

`HISTORY_ACTIVE_PROJECTION_ENABLED` admits an exact current active
record token into the same native wire projection contract as settled
history. The owner applies active visibility, instruction scope, region
assignment, local metadata policy and artifact admission to its base and
optional draft. The normalized batch and independent raw compatibility
pin are cached by the exact record token. A subsequent draft update or
record replacement cannot reuse the old projection; an existing caller's
immutable pin remains valid. Warm hits use a read Lease. Unsupported
model/artifact policy selects compatibility before operation admission.

The request's active batch reaches the model host and budget as an
owning native pin, with only externally authored suffix messages in the
canonical JSON envelope. No suffix means the host reuses the exact
native message batch; a nonempty suffix is joined once with a reserved
native vector. The budget book uses the active batch as a separate
segment and reuses fingerprint/replay/size facts by actual pin identity.
A compatibility reader can materialize the exact original active view
with its local metadata. Native projection does not retire the existing
Python active prompt-context authoring or IR write operations.

### Direct native assistant writes

The typed response and delta ports consume core-sealed values from the
model host. Terminal writes preserve the accepted message, applying only
the history owner's semantic kind, timestamp and provisional-tool state.
A native delta appends text/reasoning into the current draft, coalesces
adjacent compatible parts, indexes call/item identities and increments the
existing round/record revisions. Old snapshots remain immutable. Starting
or changing response identity requires sequence one; subsequent deltas
must match the current draft and consecutive sequence, and cannot follow a
terminal replacement. Native refusal is not retried via a JSON write.
Deferred preview remains non-publishing until the accepted terminal arrives.

### Native tool-result publication and rollback

With `HISTORY_TYPED_TOOL_RESULT_ENABLED`, `prepare_typed_tool_result`
transfers the authored result's fixed strings, boolean, effect enum,
snapshot-reference values and optional catalog hint through Portal. The
only JSON payloads are the optional open structured and context-delivery
objects. The facade does not build or deserialize a complete result
envelope. Native IR validates UTF-8, identities, explicit effect, the
original aggregate node/depth/encoded byte bounds, and the open objects
before handing the result to the same publication path. The ordinary
scalar path does not compute escaped JSON size when a conservative
bound already admits it. Old installed images use `prepare_tool_result`
or `prepare_hinted_tool_result` explicitly; refusal is never retried.

The shared publication path accepts the authored result
and new message identity. It validates exact pending call membership on
the native visible record, derives the tool message/timestamp, and uses
the existing detached candidate, generated TurnPublication phase and
epoch fence. Publishing closes the prior open round and installs the
prepared record and success index. The optional immutable rollback proof
contains the exact predecessor batch and metadata, table identity,
successor token and call identity. Rollback prepares that old visible
record under a fresh token; repeated, foreign or stale proofs refuse.

Reference-bearing consumers may register paired reference hooks instead
of demanding full compatibility snapshots. The history owner issues
canonical typed reference pins; the native snapshot ledger consumes them
directly through Portal. Portable and explicitly legacy reference readers
materialize only those facts. Unknown whole-turn listeners select the
compatibility route before preparation. Validation can reenter but cannot
publish a stale candidate; no external callback is made during native
publication.

### Owned user/context mutation and exact active facts

The context append contract has three typed kinds: one tracked user
interjection, a user context batch (with optional expected revision and
observation coverage), and a prompt context batch (with required expected
revision and whole prompt-context state). The native owner checks roles,
identities, exact duplicate equality, pending calls and revision semantics
before creating the detached replacement. An unchanged request has no
candidate/ticket and does not change the record token. The same native
reference hooks validate and transfer ownership for changed records; the
turn identity is issued by the pin, not reconstructed by the Facade.

Active selection issues detached facts and a raw immutable pin for the
exact record token. It caches active visibility by token, reuses the raw
pin for wire projection, exposes targeted evidence positions, and refuses
stale token use. Full turn/message materialization is only an explicit
compatibility reader. The contiguous owned batch is not yet a segmented
append-only active storage representation.

### Owner-local Prompt Context planning

New candidate snapshots cross Portal as typed state/event inputs, role,
revision, normalized authored text/image parts (or canonical authored
extension IR), and exact semantic bytes for the portable digest spelling.
The history owner computes the digest, source sequence, stable title,
event deduplication, withdrawal/restoration, prefix evidence, rebase
exclusion, checklist echo coverage and rendered records. Existing metadata
remains the compatible persisted ledger. The calculation is side-effect
free with respect to published history; its typed additions and coverage
are delivered directly to the existing generated TurnPublication
transaction, without reserializing native messages through Python.

The planner uses the existing epoch-owned preamble, not the Python
compatibility copy. It reuses a token-scoped active visibility index.
Settled checklist evidence pins carry immutable selected positions; the
owner caches the derived checklist view by the exact selection identities
and active turn, invalidating on closed-history changes. The ordinary
native planning route does not materialize either active or settled
evidence in Python, and unchanged plans allocate no publication candidate.
Portable authoring and explicit legacy listener compatibility retain the
previous pure Python planner as the differential reference.

Only newly authored candidate conversion remains at the facade (including
the original JSON digest spelling and legacy part coercion); other
PromptCompiler fragment assembly and the returned cold preamble/read
views are still separate migration boundaries. The mutable active batch
still copies the locally owned prefix for actual publication.

### Owner-local record actions and terminal closure

The record-action port is a typed sum of assistant discard, conversation
reply, and terminal settle/interruption/abort. Optional discard and reply
have explicit unchanged receipts (including an absent active record).
A normal closure preserves the cut-covered prefix and reuses the sealed
message batch when no closure rewrite is necessary. Reply metadata and
revocation of an appended draft also reuse the sealed batch. Only the
affected native record is changed; no compatibility IR is read back to
perform these decisions. Status, membership and physical-position identity
have separate scalar/index readers.

Incomplete closure removes only unresolved tool calls, preserves accepted
results and reasoning, retains unaccepted assistant drafts as canonical
private diagnostics, filters authored tool context by actually committed
call identity, and appends a generated assistant closure only when required
by the closed tool protocol. It delegates replay repair to the exact
shape's stateless image operation (`pal_model_replay_repair_v1`), using
the trusted package image root. The typed descriptor is validated before
the call and its image is held only for the synchronous pure conversion;
no endpoint, HTTP credentials, live service or module-owned view enters
history. Missing/incompatible/invalid images refuse before publication.
The payload-only compatibility build without shape images selects the
portable incomplete-close path before admission.

All changed values and predecessor rollback proofs are detached; existing
Jacquard TurnPublication and round retirement own physical publication.
A rollback proof binds table, turn, successor token and prior immutable
record; an intervening publication or foreign proof refuses. The guarded
RecordClosureRollback formal model imports the generated publication
relation and checks stale closure, stale/foreign rollback and pending-call
settlement mutants. No separate mutable native lifecycle machine is
introduced.

A canonical Responses compact projects a detached cut into pinned ranges of
immutable history batches. Each range exposes only the selected messages. The source uses the last captured stable preamble. The next
request uses the current preamble and the live suffix after the physical cut.
The logical input retains local metadata for budgeting and explicit reads.
The wire and logical inputs share one sealed index of immutable message ranges.
A read-only metadata view omits local fields during model reads. Explicit
logical reads retain all fields. Both read the original parts and replay.
Continuity conversion and detached draft tails can still own separate messages. Count,
evidence and submit reuse the same projection without flattening the cut.

On images with `HISTORY_COMPACT_SUCCESSOR_ENABLED`, the history owner also
pins the current R at the captured physical cut. R can reuse a message ID
from L. The pin records the number of leading system and developer messages.
After the endpoint returns its compaction window, insertion at that offset
splits at most one range and shares every original body. The pending request
and the seeded request survive later changes to the history table. The
endpoint count reads the seeded view directly. Older images and R that needs
plugin artifact exposure use the compatibility projector.

Without an anchor, semantic compaction on an admitted direct endpoint can
append its checkpoint instruction to a complete frozen batch. Hot-only
requests still require their anchor. Projection requiring plugin artifact
exposure, incompatible replay, or incomplete coverage uses the existing
compatibility preparation before submission.

Replacing a settled turn gives its complete history a fresh record token. If
the old record had a sealed model projection, the owner may carry that batch
forward after checking the message sequence, model-visible metadata and
visibility inputs. A change solely to local metadata such as a conversation
timestamp reaches full history readers while preserving the batch identity
used by the endpoint. This comparison happens on replacement. The normal
request path consumes the published batch.

On a native resident, the Responses compact candidate carries its sealed
output directly into the L1 install transaction. The builtin dialogue
archive contributes a lookup reference and stages its records before
publication. The turn table validates the cut and the seed envelope, attaches
the immutable output and prepares the same replacement ticket used for
text checkpoints. The installed seed owns its ordered replay JSON. Explicit
external decorators still receive the public mutable entry that they can
inspect or change.

### Detached cold checkpoint record import

`HISTORY_COLD_RECORD_ENABLED=7` binds the native cold-snapshot and
summary-identity/presentation publication contract.
The normal mapped-journal startup path receives admitted detached
MessagePack records, Memory ledger and optional saved root from the
resident manifest (version 7). The Memory module shell is empty. The
root identities are normalized once in native code and the record/root
bytes feed the private table, without Python root coercion or repacking.
The same records bytes feed the native original-reference inspector. The inspector validates original messages, including
drafts, and returns only their explicit retention reference values.
Canonical values cross Portal as typed rows; noncanonical legacy authored
references retain their exact original values for the cold converter.
The existing result-store recovery validation and ownership order remain
unchanged. No arbitrary text/structured result acquires protection.
The explicit in-memory snapshot converter still supplies one bounded
MessagePack value (records and optional root); neither path creates
Python L1TurnIR objects or performs a per-record JSON text round trip.
The persistence reader retains object order and enforces durable bounds.
The native scanner and table currently decode the detached bytes
separately; sharing a native prepared value is further integration debt.
The native decoder applies explicit
defaults for absent historical fields, preserves accepted records and
owner annotations, separates unfinished drafts, and refuses contradictory
record evidence and malformed present containers. The old unsigned
Anthropic reasoning-only interruption format is recognized solely in
the historical record converter (not a live model selection rule).
Changed historical replay records use the existing per-shape repair image;
a refusal remains a refusal. No operation is submitted by this decoder.

The table reuses the existing exact replace-all preparation ticket and
publication relation. A failed inventory has no partial receipt, and
publication requires a detached empty candidate. It furnishes the tracked
conversation identities and the first summary message/metadata, so the
compatibility Continuity view can be constructed without reading back
the full history. Ordinary cold snapshot preparation joins the saved
root to the exact pending native record inventory in the same command.
The owner compares the original frozen prefix against that candidate,
produces the repaired or unchanged cut stamp, and discards the pending
table on a root refusal. A successful receipt contains the exact ticket
and detached stamp; the native cut owner is still prepared separately
before live service publication. The explicit authenticated parked cursor
import is unchanged and remains separate; the ordinary decoder never
admits continuation authority.

The no-exception detached driver and Python differential suite
`test_native_cold_history_record.py` compare against the existing
portable normalizer, or a separately pinned legacy source supplied by
`PAL_NATIVE_COLD_HISTORY_LEGACY_ROOT`. They use historical fixtures only.

### Published continuity identity

The native TurnTable owns the selected compact summary's turn identity,
source identity and exact record token. Selection is prepared alongside
each table candidate; append/replace/replace-all and compact replacement
publish the prepared index with the existing record transaction. Abort and
stale candidates cannot change it. The selected record is retained even
if its summary is removed (the historical compatibility behavior), and a
later append may install a new summary. Ordinary reads consult the small
index rather than scanning settled history. An exact changed record may
be re-read for direct record revisions.

`L1TurnStore` in the native composition no longer owns a parallel summary
selection. Its `Continuity` value is a presentation cache keyed by the
native record identity/token. On a cache miss it reads an exact native
summary presentation rather than decoding the whole selected turn. Cold
restore consumes that same typed presentation before publication instead
of rebuilding an LLMMessageIR. The rendered text and continuity wrapper
share the native frozen projection's single implementation. Legacy
metadata display coercion and replay-envelope validation remain unchanged
at the compatibility DTO edge. Portable storage retains its original
behavior; the outer Memory service remains integration debt.

### Native read-only model-control projection

The Portal History owner exposes `control_projection` from the exact
preserved idle selection. Ordinary generation keeps its existing
projection and does not scan IDs for control continuity. The preserved
selection retains next-user scoped instructions; the old ordinary
control guard still rejects a view omitting them. An active record,
foreign/stale selection, duplicate continuity or ambiguous anchor
cannot masquerade as an exact control view. The native owner projects
the installed text/opaque seed using the existing compact-continuity
codec and caches the immutable seal. Legacy text summaries outside the
frozen cut use the exact explicit anchor or the same visible-user
choice, but never write the anchor during advice. If the anchor is
absent, the detached seed follows leading instructions. This cold
compatibility placement seals only the affected batch and a new series
of unchanged pins; warm advice reuses that series. A settled mutation
retires the derived owner cache. No provider call, publication,
execution authority or cut mutation occurs.

The Python facade receives typed pins and exact control facts. An
explicit compatibility consumer can request the detached raw seed
through `read_control_seed`; its immutable view remains valid after
table replacement. This cold reader does not participate in native
model-switch advice. The current advertised
`HISTORY_CONTROL_PROJECTION_ENABLED` contract requires both Portal
exports; a partial export refuses rather than falling back silently.
Genuinely unsupported historical placements and older images retain
their previously explicit compatibility path.

### Conversation timestamp ownership

The native turn table owns the first observed assistant timestamp
ledger and consults the actual published turn's tracking metadata.
Owned stream operations (sealed delta, sealed terminal response and
the explicit message converter) stamp the changing draft during the
same native call. The timestamp is independent of the semantic request;
legacy noncanonical annotations remain in the existing owner-track
variant. The previously admitted stamp takes precedence over a later
fragment's offer; after cold restoration an existing draft retains
its original authored stamp. The native UTC clock supplies an absent
stamp.

The owner retires absent keys in the successful table publication for
compact/whole replacement, while the surviving R keys retain the
existing values. This is an in-place owner-only cleanup, not a second
history publication or a Python membership export. Normal streaming
does not enumerate L. Clearing/replacing the whole root retires dead
keys; cold restoration creates a new table and does not create a
Python tracking set. Explicit low-level timestamp APIs remain available
for independent validation and the non-owned compatibility path.
Native bootstrap requires the advertised owner contract.

### Offline embedding migration journal

`embedding_journal.hpp` owns the existing active
`memory/embedding-migration.json` and per-run archive snapshots under the
offline runtime lease. It reads exact predecessor records, compares a
SHA-256 token, and admits only the event/target phase from the generated
`embedding_migration_phase.inc` relation. Candidate transitions require
the reserved unpublished generation and the expected current source;
configuration and completion require the published candidate, and
completion additionally checks the actual configuration's committed
digest. The initial transaction durably retains the exact before-config
before publishing the active record. The active record is authoritative;
an archive failure after a head commit reports committed head extent,
and only explicit resume synchronizes the directory and reconciles the
per-run archive before any further effect. Read-only inspection does not
repair. Normal callers must hold the existing offline runtime/package
lease; arbitrary manual file writers are not governed by that lease.

The storage API retains the historical JSON record format and archive
names. The Python orchestration adapter only supplies proposed detached
event payloads and consumes the exact committed receipt; the provider
facet and remaining migration orchestration are not part of this journal
owner. No generic Python journal read/write is used by the admitted
migration path.

Reproduce the generated relation and bounded receipt safety proof with:

```sh
python3 scripts/native/spec/check_embedding_migration.py \
  --jacquard <pinned-jacquard-root> --jar <pinned-tla2tools.jar> \
  --output <private-output-directory> \
  --driver <build-directory>/native_embedding_journal_driver
```

The generated phase, dependent safety model, expected counterexamples
and native relation grid are checked together; storage payload guards
remain covered by the actual fixture and interruption tests rather
than being assumed from the topology alone.

### Native embedding resume coordinator

`embedding_resume.hpp` is the actual synchronous offline coordinator.
Under the existing offline runtime lease it opens and reconciles the
journal, recovers abandoned generation fences, observes the exact source
and configuration, reserves/snapshots the candidate, and advances the
generated durable relation. The index provider is a single scoped
type-erased `Facet` with owning values for open, prepare, refresh,
representative retrieval and close. It cannot select a different
generation or publish a journal/catalogue/configuration result. The
Python Portal edge reacquires the GIL only for those declared calls;
native storage operations execute outside it. No callback is retained
after the operation returns.

Native inventory determines whether another bounded refresh is needed
and verifies observed progress. Native numeric coverage checks the
actual ready row, profile fields, declared space dimension, finite
nonzero vector and canonical primary coverage. The provider owns only
its vector index implementation and representative retrieval. Before
publication the provider repository closes; the existing reindex owner
rechecks coverage under its exclusive candidate writer fence and proves
the source/candidate content digest. Its other existing content-only
publication contract remains explicit; the migration coordinator always
selects complete embedding coverage. Post-publication recovery does not
open a provider or repeat the publication. Configuration publication
and the final journal acknowledgement use the preceding Native owners.

The receipt preserves the exact journal extent and separate recovery,
snapshot/reservation, seal/publication and configuration extents. An
already completed run acknowledges its record without rewriting it.
There is no new handwritten lifecycle topology; all the durable events
are accepted through the EmbeddingMigrationPhase relation above.

### Native embedding declaration and legacy provenance admission

`embedding_start.hpp` adds the actual migrate and legacy upgrade entries
to the same scoped facet coordinator. It owns bounded non-follow patch
file input, exact before/target configuration digests, initial run ID,
source generation observation and initial journal publication. The
independent advisory planner and this owner share
`embedding_url_policy.hpp`, a provider-URL parser with no I/O. A build
without the library parser explicitly refuses URL edits. Before any new
candidate or provider open, resume re-renders the durable target and
requires its exact stored digest.

Legacy provenance checks inspect the actual generation database and, for
the established split layout, the original monolithic database. An
already identified or empty generation returns an explicit no-work
receipt without binding a provider. The upgrade resumes an incomplete
unpatched legacy migration, rejects a conflicting configured migration,
and uses the current journal's exact predecessor for policy changes.
The provider's description operation only produces its typed identity
from the detached resolved settings; no provider network operation is
needed until index execution. The other facet operations remain as above.

### Coherent history selection and continuity identity

The live History table exposes a version-1 selection-identity receipt.
Both the cached read and cold selection return the owning selected pins
and exact summary turn/source/token under the same owner access. It
does not read summary presentation. Warm receipt reuse preserves the
same immutable selected view when the identity is unchanged; a changed
identity is an explicit new detached observation even if the settled
pins themselves remain reusable. Native default composition requires
the new declaration and actual bound method. The prior selection
method remains for explicit older comparison fixtures.

### Warm Compact suffix coverage

`warm_suffix.hpp` accepts immutable settled batches and active/frozen
input pins through one Portal contract. It checks the exact cached
model-view prefix against raw L (including cut-owned continuity seed
substitution), eligible unique live identities, the confirmed anchor,
and exact ordered suffix coverage against the same raw cut. It returns
only batch ordinal/offset/count ranges. A coverage refusal is distinct from an invalid input; neither
returns partial ranges. Adjacent messages in one pin can form a single
range even across internal slices. The ordinary native facade uses this
receipt without materializing selected bodies or walking all batch IDs
in Python. The existing native range composer then verifies the composed
receipt and applies the dynamic region overlay. Model-view anchor prefix
equality retains its existing rule, now proved in the same native
operation; explicitly portable histories use the comparison oracle.
The passive contract binds the planner at composition
(`HISTORY_WARM_SUFFIX_ENABLED=2`); it does not inspect model or tool
metadata for request admission.

### Detached selected continuity seed

The coherent settled selection receipt (identity version 2) includes
an opaque native selected-seed facts pin on a cold selection. It binds
the table, summary record identity, selection membership, duplicate
identity evidence and the first visible immutable batch. A warm
unchanged receipt omits the pin; the facade retains the previous one.
A different input-specific selection cannot revoke these detached data
facts. Seed projection revalidates the current summary identity and
cut, checks only the independently pinned active R and authored
boundary fragments, and returns one exact raw/wire seed pair. A replaced
summary refuses new projection with stale evidence; an already returned
raw pin remains readable. The ordinary public summary presentation
contract is unchanged; only explicit compatibility reads decode the
returned seed body. The default passive contract requires
`HISTORY_SELECTED_SEED_ENABLED=1` and identity contract version 2.

### Durable legacy text continuity anchor

The History owner prepares the legacy text-summary anchor as a typed
metadata-only replacement against the exact current summary turn,
source and record token. It chooses the first durable eligible user in
physical history order from the supplied visible identities, or the
standalone continuity ID when none exists. An existing nonempty anchor
is an unchanged receipt. The candidate uses the existing Jacquard table
publication relation; it is invisible until the exact ticket publishes.
The facade retains typed reference validation/change callbacks and, for
an explicitly legacy observer, only the exact summary old/new DTOs.
Neither observer path enumerates or materializes the L1 history.
The default binding requires `HISTORY_CONTINUITY_ANCHOR_ENABLED=1`.
Read-only advice continues to project virtual anchors without mutation.
