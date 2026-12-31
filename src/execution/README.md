# Native Execution routing and lifecycle admission

> Historical pilot flag names in this document refer to explicit differential
> test inputs. Default Native startup rejects ambient pilot overrides;
> they are not runtime configuration switches.

The immutable `DispatchIndex` owns generation-scoped alias and
canonical/target lookup. It compiles one typed manifest with alias,
invocation mode, provider visibility, canonical identity and opaque
one-based record/callback slots. Duplicate aliases, duplicate canonical
targets, duplicate/out-of-range slots, missing canonical groups and
invalid mode/visibility combinations are explicit failures. A failed
manifest has no usable partial table. A generation is immutable after
construction; readers do not mutate the table or need an index lock.

The native model selection performs a single alias lookup: a published
indirect native-function alias selects indirect mode only for the exact
provider-visible name. Hidden or whitespace-altered indirect aliases
still return the original wrong-mode rejection. Direct and indirect
resolution, registered canonical bindings, and sorted target discovery
use typed native receipts. An opaque slot maps to a compatibility
callable/record of the same captured generation; it is not a capability
grant. The Python adapter checks the receipt's slot and identity rather
than silently falling back to its old route dictionaries.

Enable `PAL_NATIVE_EXECUTION_PILOT=1` on a native resident. The
`EXECUTION_ROUTES_ENABLED=1` capability is part of the ordinary compiled
native extension, independent of HTTP and IR feature selection. Bootstrap
refuses an absent feature explicitly. On the route-only selection, registry construction and
Python pointer publication are unchanged; the selected route
factory is carried through mount/unmount, implementation adoption, and
in-process Bunshin private/scoped generation compilation. Old generation
snapshots retain their immutable route data but cannot revive revoked
binding admission.

The dispatch index itself is a pure build-and-read value relation, not
a mutable state machine.

## FF-owned lifecycle gate

Enable `PAL_NATIVE_EXECUTION_GATE_PILOT=1` at native bootstrap to select
both the native dispatch index and the gate; the route-only pilot remains
independent. The new capability is `EXECUTION_GATE_ENABLED=1`. The gate
is available without HTTP or History IR. Missing capabilities are explicit
startup failures, not silent fallback.

The gate is a single FF/libuv owner lane for the host's shared lifecycle
fence. Python synchronous compatibility callers may block independently of
the Python event loop, so this lane currently has its own native thread
rather than running on that loop. Only the FF owner mutates the waiting
queues, active reader count, writer and one-use ticket relations. New
readers cannot pass a waiting writer. Same-task nested async admissions
reuse an outer admission; child tasks do not. Typed outcomes distinguish
full ingress, invalid input, duplicate/stale ticket, closed and busy.
A failed grant delivery reclaims that exact ticket, and closing a live
gate refuses rather than dropping its ownership. The bounded FF ingress
reserves completion credits independently of submissions and observations.

The Portal adapter submits a non-recycled ticket with a receipt socket.
Async callers await the socket through the ordinary event loop without
dispatching an acquisition worker into Python's thread pool. Sync callers
wait on the same contract. Each grant has one exact release; cancelled
queued callers drain their grant and release without entering a handler.
Actual in-flight synchronous handler workers still drain under the existing
Python worker ownership contract before releasing the native fence. This
preserves the legacy cancellation semantics, including repeated cancellation.
The native owner never invokes Python callbacks or acquires the GIL.
Host shutdown closes the shared lane after module shutdown; extension
adoption shares the host's existing lane.

`lifecycle_gate_phase.inc` and `lifecycle_ticket_phase.inc` generate
the Jacquard occupancy and one-use ticket machines. The corresponding
TLA+ topology and bounded safety models verify coherent reader/writer
occupancy, writer preference and terminal ticket transitions. The
verifier compares the emitted relations and actually runs TLC; it also
checks that four intentionally broken models yield counterexamples.
The bounded model does not prove FF delivery, arbitrary payload guards,
OS receipt delivery, or actual worker completion: those require native
and compatibility behavior tests.

## Atomic native registry publication

`PAL_NATIVE_EXECUTION_REGISTRY_PILOT=1` selects the route index, lifecycle
gate and registry authority together, requiring
`EXECUTION_REGISTRY_ENABLED=1`. Route-only and gate-only selection remain
independent compatibility paths. There is no fallback on an absent
native capability.

The same FF lane owns the monotonic committed revision, issued mount
identities, and complete current membership. A fresh mount begins
Prepared and is not callable. The Python compiler still builds an
immutable `ToolRegistryGeneration` with the native route index and
callback/descriptor payloads. The owner validates the expected revision,
candidate successor and complete unique mount identities before
preparing a replacement relation. Publication activates its prepared
mounts and retires removed identities in a single owner command; failure
does not change revision, membership or old admission. Explicit withdrawal
of a failed owner can keep its metadata until rebuild but never revive
it by retaining it. Retired identities are never reused and do not need
a growing historical tombstone map.

The registry has exactly one bare Lease write authority, held by the FF
lane for its joined lifetime. Gate request, release and abandon operations
take a typed read loan by value for the duration of their synchronous
reduction; queued tickets retain only mount identities, never the loan.
A later grant after publication therefore borrows the current registry
again. Registry writers and readers run only on the owner lane; producer
threads submit owning request values through FF, not registry leases.
No shared decorator or atomic access counter is needed for this relation.
The gate no longer stores a raw registry reference.

The compatibility layer retains the immutable Python generation payload,
not a second liveness bit or revision CAS. It captures and publishes
that payload under the existing registry lock (needed while the Portal
receipt crosses without the GIL). The native owner never touches Python
objects or acquires this lock. Extension staging is uncallable until
committed; a concurrent publication makes its base stale. Activation
rollback compiles fresh mount identities against the currently committed
generation, retaining unrelated intervening publications. Adoption
keeps the host owner. A stale module handle cannot retire its replacement.
The optional private generation path activates a distinct Private token
without changing the host revision and retains borrowed mount identities;
private tokens cannot become published mounts. Independently constructed
scoped runtimes retain their own backend selection.

The normal guarded tool submits its mount identity along with the
lifecycle ticket. Grant-time admission checks that identity in the
same FF operation: there is no second per-tool `live` probe or native
round trip on this path. A queued withdrawn mount gets a typed refusal
and never acquires occupancy. A grant before withdrawal retains its
lease until its actual worker exits. Same-task nested or owner-managed
calls check their exact mount on the same lane without requesting a
second lease. The lane returns the retired ticket’s admission credit before publishing a
terminal refusal, so its receiver can immediately close a quiescent gate.
A terminal refusal retires the ticket, including when
cancellation and withdrawal coincide. Foreign owners, stale revisions,
invalid manifests and withdrawn mounts remain distinct failures.

`mount_phase.inc` is the Jacquard lifecycle for Prepared, Published,
Private and terminal Revoked. The emitted TLA+ relation and two
business safety models check irreversible withdrawal, valid membership,
atomic retirement, revision CAS and grant-time liveness. The registry
model bounds two issued identities and two committed revisions; actual
FF, Portal, compiler payloads and worker completion are separate
runtime obligations. The repeatable verifier runs TLC and four
intentional counterexample cases.

## FF-owned compatibility worker settlement

`PAL_NATIVE_EXECUTION_WORKER_PILOT=1` selects the route, gate and
registry pilots and the worker authority on that same FF lane. The
extension must declare `EXECUTION_WORKER_ENABLED=1`. The typed gate
configuration can reserve bounded worker slots; the original integer
configuration keeps worker capacity zero and does not enlarge the
gate-only FF queue.

A synchronous callback invoked from an async tool receives a
non-recycled native worker identity before submission. If the caller
has a current-task lifecycle ticket, the native worker pins that exact
granted ticket. ContextVar inheritance does not let a child borrow
another task's lease. An owner-managed worker without a lease still
pins host close. The owner rejects premature release or abandonment
of a pinned lease. Worker capacity and gate admission share a bounded
close-credit domain, with sufficient reserved ingress/completion
credits for the valid claim/cancel/settle operations.

The compatibility ThreadPoolExecutor continues executing Python
callbacks. Its worker asks the FF owner to claim before calling the
handler. Cancellation of a queued reservation wins against a later
claim; cancellation of a running worker records a signal only. The
adapter retains the actual concurrent Future, and a signal-only
asyncio notification wakes the caller when that Future completes.
It never treats waiter cancellation or handler return alone as
executor-completion evidence. Repeated cancellation drains the actual
Future. Returned, raised, skipped, executor-cancelled, submission-failed
and claim-failed observations are distinct. The owner accepts the
matching one-use settlement and detaches the exact parent only then.
The raw Python result/exception is retained by the compatibility
caller; a cancellation discards a returned unstarted coroutine and
preserves the original cancellation reason and redacted failure
diagnostics. Direct inline synchronous handlers and genuinely async
callbacks remain their existing effects, with their existing fences.

`worker_phase.inc` generates the Jacquard Queued/Running/
CancelledQueued/Cancelling/Settled lifecycle. The TLA+ safety model
composes it with the generated parent-ticket relation; it distinguishes
external executor completion evidence from cancellation. Actual TLC
checks premature claim, settlement and release guard mutations.
The bound is one attached worker and one parent ticket; multiple
attached workers, detached reservations, exact identities and actual
executor completion have independent C++/Portal/runtime tests.

## Native result policy and typed settlement plan

`PAL_NATIVE_EXECUTION_RESULT_PILOT=1` selects the result policy together
with the existing route, gate, registry and worker pilots and requires
`EXECUTION_RESULT_ENABLED=1`. The policy itself is also independently
usable without HTTP or History IR. The record's captured generation
selects the result rules; replacement, implementation adoption and
private/scoped generation compilation keep the selected backend.
Policy compilation precedes publication, so an invalid native policy
cannot retire an existing mount.

The native immutable `ResultPolicy` compiles effect kind, idempotency,
retry policy and receipt requirement. `ResultFacts` contains only
discrete typed owner facts: the source of the observation, optional
actual effect receipt, requested pre-effect rejection and optional
owner retry directive. The plan distinguishes returned output requiring
validation, missing receipt, failed/rejected owner result and already
validated completion. It carries the valid-output effect and both the
failure effect and retry decision for the validation-failure branch.
Output validation is performed once by the authored Pydantic or MCP
validator; it cannot reinterpret the observed effect or invent a new
retry decision. Required missing receipts exit before output validation.
The built-in validation branch retains its not-applied semantics.
Author-authored typed failure/rejection results remain unchanged;
prevalidated complete values are not revalidated and exceptional actual
effects remain visible. Explicit owner retry directives retain their
existing precedence. Invalid policies/facts receive explicit typed
refusal.

The lightweight shared `ir::Effect` type is the existing Prompt IR
enum, not a parallel execution outcome enum. The Portal adapter uses
strict numeric enum and boolean converters, no JSON reserialization.
A bounded cache shares immutable native policies (128 entries) and
their discrete decision receipts (256 entries); neither includes
handler payloads, texts, identities or mutable operation state. A
repeated identical plan needs no native crossing. Only the explicit
portable selection uses the Python reference reducer; the native
backend never falls back to it. The full 86 valid policy combinations
and 8,772 source/receipt/retry cases have cross-language parity checks.
This is a pure finite value relation, not a lifecycle state machine.

## Native output geometry and presentation

`PAL_NATIVE_EXECUTION_OUTPUT_PILOT=1` additionally selects the native
output rules and requires `EXECUTION_OUTPUT_ENABLED=1`. The captured
result-rules backend carries its output geometry/presentation port through
the same immutable registry generation, adoption and scoped views.
The portable selection has an explicit reference reducer.

The native geometry receives counts, not text: effective character
limit, actual body length, preview preference, hint length and omission
marker length. All positions are Unicode code-point offsets, matching
the compatibility string and existing file-delivery manifests. The
plan selects full text, head/tail, empty, or the minimum prefix/fact
envelope. Saturating subtraction and bounded interval arithmetic
preserve zero/tiny budgets and prevent integer wrap. The adapter applies
the returned spans with CPython's Unicode slicing, retaining emoji,
combining marks, BOM and line endings exactly. No UTF-8 encode/decode
or full-text JSON copy is needed for a geometry decision. The existing
bounded facts-first JSON block parser remains the owner of that payload;
the native prefix/fact plan grants no source proof.

For budgeted file deliveries the same native operation projects source
spans onto the displayed head and tail. The complete proof is validated
before exposing any projected interval; invalid coordinates, invalid
line/visible lengths or out-of-domain counters produce a typed refusal
and no partial grant. Omission markers, headers and snapshot hints do
not gain source authority. Partial spans preserve their exact line
fragment coordinates. A truncated manifest always drops complete-file,
empty-file and inherited authority. A malformed proof preserves the
operation result and snapshot but reports a delivery error. If preview
projection itself fails after a successful snapshot, the full text and
snapshot are retained with an explicit delivery diagnostic; it does
not silently retry through the Python reducer.

The presentation plan selects the exact metadata fields for complete,
rejected and failed results, including exceptional known effects,
delivery errors, recovery and affordances. Metadata values, their
redaction and structured serialization stay with their current owners.
The bounded 128-entry cache retains only immutable metadata bitmaps,
not payloads. A warm identical metadata decision does not cross
Portal. Ordinary unbudgeted complete output does not send its body
to native code. Snapshot matching also avoids encoding and hashing
a body solely to compare an empty reference set.

On the Native facet, owner-selected public error facts and result-specific
suggestions travel separately from the business output and invocation receipt.
The facet checks suggestions against the pinned tool table and input schemas,
deduplicates them, and caps them at three actions within 2 KiB. After budgeting
or spilling the body, the host renders the checked model metadata, attaching
failure effect/retry from the receipt. Ordinary successful results receive no
suffix. Suggestions do not grant authority or execute a tool.

The physical snapshot store still owns atomic file capture, SHA-256
receipts, history reference retention, restore and reclamation.
This slice does not change file permissions, sidecar RPC or source
edit authorization; it only determines the actual delivered geometry
and refuses invalid proof. These are stateless value transforms, not
new lifecycle state machines.

Remaining Execution ownership: arbitrary Python callback payloads,
author-side schema compilation and tokenization, author-owned Pydantic/custom and MCP
validation, Python callback execution, true async effects, text
serialization/redaction, snapshot persistence/ownership and L1
commit. Native result/output plans do not prove physical effects
or authored validators. Sidecar Portal RPC stays unchanged.

## Native immutable discovery catalog

`PAL_NATIVE_EXECUTION_CATALOG_PILOT=1` selects the catalog alongside
all preceding Execution pilots. The extension must declare
`EXECUTION_CATALOG_ENABLED=1`. The candidate compiler still validates
authored guidance, JSON schema, conditional terms and domain-alias
ownership before publication. A pure native catalog receives the exact
generation, normalized visibility fields, and opaque author-compiled JSON
projections. It validates structural membership before making the
candidate available; duplicates or malformed structure produce typed
refusal. The JSON is schema/presentation data, not another invocation
or RPC protocol, and the C++ owner does not parse untrusted author code.

The native owner stores the immutable full search rows, input/output read
contracts, provider specs and visible domain directory. It filters by
owner, namespace, family, module and required tags, returning stable
sorted alias identities and exact case-insensitive alias evidence.
A selected/excluded alias is not execution authority. The existing
registry mount/ticket path still controls actual invocation.

Python compatibility mapping views retain the exact native instance,
materializing immutable payloads only on access. The prompt surface
gets the provider batch in one Portal operation, not one round trip for
each tool. The compatibility model path lazily freezes that complete,
identity-checked batch once per generation. Warm requests shallow-copy
only the outer dictionaries; immutable nested schema views are reused.
A partial or failed receipt never populates the cache. The cache is
derived data, not a second publication authority; future native-only
shape consumers need not materialize it at all. The read-tool path selects its compiled contract from the
catalog. Old views remain readable after a generation is replaced and
cannot look up new aliases. A failed candidate catalog cannot publish
or revoke an existing mount. The selected factory propagates through
adoption and scoped generations. There is no fallback when a requested
native capability, build or receipt fails.

The existing authors' Pydantic/MCP validators, callback records and
lexical/purpose/intent/fuzzy ranking remain on the interpreter side.
The ranking compatibility map contains only the fields it needs, not
the full schema/presentation payloads; native selection supplies
visibility, and only selected hits/suggestions materialize full search
rows. Tokenization stays with the existing Unicode/Jieba owner. This
slice is not a rewrite of the search relevance policy or a claim that
all handler/schema ownership moved. The immutable lookup/filter
relation introduces no lifecycle state machine.

## Installed resident discovery

The installed resident builds its search index from the tool generation.
The catalog selects visible aliases before ranking. With an owner domain,
the ranker uses only that domain and the supplied filters. Without a domain
it tries keywords first, then purpose ranking on a miss. Rank failures
return an error. A directory lists visible tools for navigation separately
from matches. Namespace filters use the registered namespace. For example,
`read_checklist` is an operation with a local read effect.

`search_tools` defaults to three hits. Both `top_k` and `limit` accept 1
through 5, with `top_k` taking precedence. For a precise match the default
keeps only ties for the best score. `truncated` reports pagination and
`omitted_weaker_count` counts only lower scores omitted before pagination.
Optional `facets` count all ranked candidates, including those omitted.
The catalog supplies classification fields from the same generation.

Use `man_tool(name=..., view="input")` for an input contract. The output
and full views require a published output schema. The registration stores
it alongside the validation schema, separately from the model-facing
function definition. Use `call_tool(name=..., args=...)` for indirect
execution. The resident also accepts the prior native spelling
`alias/arguments` as a pair. Mixing the two spellings is invalid.

## Historical extension discovery ranking

`PAL_NATIVE_EXECUTION_RANK_PILOT=1` selects the immutable native rank
index together with the catalog and preceding Execution pilots. The
extension must declare `EXECUTION_RANK_ENABLED=1`. Author vocabulary,
Unicode/Jieba tokenization and affirmative-purpose clause extraction
remain explicit compiler inputs; query tokenization occurs once per
request. Conditional terms, primary/alias action evidence, normalized
purpose words and reviewed intent facts are prepared at generation
construction. Native queries consume the catalog's exact visibility
identities rather than independently granting access.

The C++ value relation preserves the portable keyword tiers, scope
and evidence guards, BM25 purpose score, conditional vocabulary,
negative/unsupported action checks, intent fusion, reciprocal rank
fusion and Unicode code-point spelling recovery. Domain search uses
the same filtered corpus statistics and exact-alias exclusion rule.
Native receipts contain only candidate identities, scores, tiers and
matched/unmatched term evidence. Python attaches the existing authored
schema payloads and presentation/facet facts. The native-selected
generation retains only labels/purpose text needed for that presentation,
not Python lexical vocabulary or ranking metadata. Absent/refused
native rank receipts never invoke the portable policy.

This is immutable pure computation and introduces no state machine.
The portable/catalog-only selectors remain explicit rollback paths.
The parity corpus compares complete observable search results for both
resident and role-scoped declarations and additional randomized queries;
separate tests poison every portable scoring/recovery function to
demonstrate the native path does not call it.

## FF-owned logical execution state

`PAL_NATIVE_EXECUTION_LOGICAL_PILOT=1` selects the logical-state owner
alongside the rank and preceding Execution pilots. The extension must
declare `EXECUTION_LOGICAL_ENABLED=1`. The existing FF gate lane owns
non-recycled logical-store identities and all mutable state; the added
bounded data-command credits are part of its existing close/admission
domain. No separate thread, Python logical lock or duplicate Python
turn-context/visibility map is created. A transient turn receives its
own store on the same lane; explicit retirement cannot modify its
resident sibling. Scoped registry overlays borrow the delegate's
actual store rather than create an unused substitute.

The owner reduces semantic input clocks, result-owned file delivery
leases, exact visible result IDs, digest selection, complete/partial
line coverage, inherited ranges and mutation snapshot expiry. Only
actually committed result IDs can contribute grant evidence. Python
parses the legacy delivery envelope into typed counters/identities and
receives value receipts; it does not reinterpret the retained grants.
A retired lifetime denies late input, delivery and snapshot writes.
The portable implementation also refuses the previously possible
hidden mutation-snapshot write into a retired tombstone. The file
facade now requires its explicit ExecutionRuntime port, rather than
discovering a commit/fallback method through reflection. The remote
worker's separate file registry/RPC contract is unchanged.

A coherent snapshot bundle captures the logical sessions and turn
contexts together. Restoration prepares typed session/context map
nodes in a detached owner candidate, checks identity and context
ownership, and atomically swaps the exact candidate's maps. Any
intervening mutation or newer prepare discards it; stale/replayed
install refuses. Request visibility is transient and is cleared on
restore. No Python backend is substituted during native restore.
A failed compatibility parse cannot alter native state; candidate
storage is bounded to one per store and cleared by mutation/close.

`logical_lifetime_phase.inc` and `logical_restore_phase.inc` emit the
Jacquard relations used by the owner. The corresponding bounded TLA+
models verify lifetime retirement, no late authority, candidate
identity and mutation invalidation. Actual geometry, digest and
parent-proof guards, and FF transport credit/join behavior remain
runtime obligations. Physical files and result snapshot ownership
are separate subsequent migration gates. The snapshot-compatible
Python serialization is intentionally materialized only for checkpoint
or inspection, not the ordinary grant path.

### Stable value and Lease access

Each mutable logical store is uniquely owned by an immovable
`OwnerCell<T>` on the FF lane. The cell holds its value and one Lease
write lineage, destroyed in that order's reverse. Read-only owner
commands borrow a scoped read access; mutating operations use the
exclusive writer. No access handle is returned across Portal or
suspension. The cell rejects direct reference, pointer, reference
wrapper and borrowed-range results at compile time. This is scoped
authority discipline, not a claim that arbitrary owning wrapper values
cannot conceal raw aliases. The pinned Lease headers are required by
every live native build, including the no-HTTP/no-IR extension.


## Result snapshot authority

`PAL_NATIVE_EXECUTION_SNAPSHOT_PILOT=1` selects the existing native execution
ports, plus the typed result-snapshot ledger on the same FF owner.
The ledger has no Python shadow reference/owner/pending map. Each stable
ledger is uniquely owned by the lane and protected by its `OwnerCell`:
lookup, inventory and conservative-state observations take read Lease access;
publication, retirement and owner transfer take exclusive access. No access
token leaves the FF command. History callbacks keep only their registration
identity and translate old/new immutable turn values into one transfer.

Capture and explicit durable recovery are the only new-identity admission
paths; ordinary own/retain must find an existing live identity. Content
identity (path, digest, size) cannot change through retention. Named owners,
history roots/turns, pending delivery, request owners, independent request
loans, and restore pins are separate types/categories. A transfer commits all
successors before dropping predecessors. A failed history transfer enters
the conservative phase in that same native command. A file's retirement
requires an unowned identity, a generated Live -> Retiring transition and
a non-recycled ticket. A Retiring identity cannot acquire new owners; exact
settlement either retires it or returns it to Live for retry. Failed physical
unlink does not erase the reference. A closed ledger has no outstanding
retirement tickets. Durable recovery is a distinct fenced import boundary,
not a way for ordinary retention to recreate a retired file.

Native capture now also owns the actual file effects. A generated capture
slot holds one persistent FF admission credit and its unique writer. Opening,
each append (or bounded shell stream-range batch), finalize and abort move the
writer into a pooled FF file awaitable. libuv executes the physical work on
its worker pool and resumes on the owner loop. The exact capture/work tickets
join before the slot can become Ready again or release its lifetime credit.
The terminal FF receiver runs the exact settlement on the owner loop
before returning the final typed result, including pre-submission allocation
or queue refusal. Capture, reap, sweep and preview no longer transport a
physical completion through the blocking caller and re-enqueue a separate
owner command. Their detached ticket/context stays owner-only while suspended;
no Lease to mutable ledger state crosses the suspension. The command and
persistent lifetime credits cover settlement until the final reply. Only the
outer synchronous Portal boundary retains a shared blocking receipt, because
the waiter can wake before semaphore release itself returns. No intermediate
native result is published to that waiter.

The writer keeps the FD, OpenSSL-generated UUID4 identity and incremental
SHA-256 context exclusively. It streams bounded chunks, syncs the immutable
file, publishes a no-replace hard link, removes its pending name and syncs
the directory. Explicit abort or failed effects clean only names that writer
created. A complete physical publish is not a retained snapshot until the
native ledger accepts it; uncertain publication preserves an orphan rather
than deleting a possibly owned identity. Native shell stream copy consumes
typed byte intervals directly in one FF job; the pure UTF-8 replacement
transform transfers valid input allocations and reproduces Python's
incremental replacement across chunk seams.

Native retirement claims are not exported to Python: FF jobs own the exact
tickets and settle every known physical outcome. Failed unlink returns the
reference to Live and exposes file/system error evidence. A bounded preview
first installs an internal nonrecycled read pin, then reads only the requested
byte intervals; no collection or ledger retirement can revoke it until the
actual read joins. Startup orphan sweep freezes the ledger's reference
inventory in a generated Sweeping phase. It refuses admission while captures,
preview pins or retirement claims are in flight, and blocks competing
native mutations until exact sweep settlement. Disable during a sweep is
sticky after its join. Only managed orphan basenames are removed; arbitrary
files and retained names are preserved. The runtime restore coordinator
also fences history publication externally.

The Python facade still converts typed authored refs, prevalidates legacy
history paths, registers Python history callbacks, and renders preview
seams. It has no managed file writer, digest context, stream-file reads,
preview reads, unlink tickets or orphan-directory scan on the selected
path. The checkpoint representation remains `{"refs": [...]}`, and the
sidecar store/RPC remains unchanged. Encrypted mmap journal persistence is a
separate migration gate. All live native builds now require OpenSSL Crypto.

Generated `SnapshotRefPhase`, `SnapshotLedgerPhase` and
`SnapshotCapturePhase` correspond to the production Jacquard relations.
`SnapshotOwnershipSafety`, `SnapshotCaptureSafety` and
`SnapshotSweepSafety` verify bounded retention, atomic owner transfer,
exact join and exclusive writer ownership, lifetime credits, preview
retirement exclusion, frozen sweep inventory and joined close. The checkers
verify generated conformance and actual TLC runs, including sixteen
deliberately broken guard/ownership variants. The models abstract file
effects, arbitrary payloads and the external restore boundary; they do not
prove disk behavior or arbitrary C++ callers.

```sh
python scripts/native/spec/check_snapshot_ledger.py \
  --jacquard <pinned-jacquard-checkout> --jar <approved-tla2tools.jar> \
  --output <private-verification-directory>
python scripts/native/spec/check_snapshot_capture.py \
  --jacquard <pinned-jacquard-checkout> --jar <approved-tla2tools.jar> \
  --output <private-verification-directory>
ctest --test-dir <ff-libuv-native-build> -R '^native_snapshot_'
PAL_TEST_NATIVE_SNAPSHOT=1 PAL_NATIVE_LIVE_DIR=<private-native-build> python -m pytest -q \
  -p tests.native_execution_gate_plugin tests/test_result_snapshots.py tests/test_native_result_snapshots.py
```

## Verify

```sh
cmake --build build/native-model --target native_execution_dispatch_driver
ctest --test-dir build/native-model -R '^native_execution_dispatch_test$'
cmake --build build/native-model --target native_execution_result_driver
ctest --test-dir build/native-model -R '^native_execution_result_test$'
cmake --build build/native-model --target native_execution_output_driver
ctest --test-dir build/native-model -R '^native_execution_output_test$'
cmake --build <ff-libuv-native-build> --target native_execution_gate_driver
ctest --test-dir <ff-libuv-native-build> -R '^native_execution_gate_test$'
python scripts/native/spec/check_execution_gate.py \
  --jacquard <pinned-jacquard-checkout> --jar <approved-tla2tools.jar> \
  --output <private-verification-directory>
python scripts/native/spec/check_execution_registry.py \
  --jacquard <pinned-jacquard-checkout> --jar <approved-tla2tools.jar> \
  --output <private-verification-directory>
python scripts/native/spec/check_execution_worker.py \
  --jacquard <pinned-jacquard-checkout> --jar <approved-tla2tools.jar> \
  --output <private-verification-directory>
build/native-model/native_execution_dispatch_driver --benchmark

PAL_NATIVE_LIVE_DIR=<private-native-build> python -m pytest -q \
  tests/test_native_execution_dispatch.py tests/test_native_execution_gate.py \
  tests/test_native_execution_registry.py tests/test_native_execution_worker.py \
  tests/test_native_execution_result.py tests/test_native_execution_output.py tests/test_native_runtime_http.py
PAL_TEST_NATIVE_OUTPUT=1 PAL_NATIVE_LIVE_DIR=<private-native-build> python -m pytest -q \
  -p tests.native_execution_gate_plugin tests/test_capability_alias_routing.py \
  tests/test_immutable_tool_facade.py tests/test_execution_extension_admission.py tests/test_execution_cancellation.py
```

The independent drivers compile with exceptions disabled and optimizer
and UBSan checks. They cover manifest rejection, exact model/direct
routing, immutable old generations and simultaneous read-only lookups,
writer preference, exact ticket release, lost-receipt reclamation,
queued abandonment, bounded admission and concurrent producers, stale
publication, atomic mount replacement, private mount exclusion and exact
grant/refusal after withdrawal, worker reservation, queued cancellation,
invalid settlement, exact parent pinning and detached close fencing,
typed result policies, invalid facts, explicit effect preservation and
failure retry relations, saturating output intervals, exact proof projection
and metadata inclusion.
The actual implementation still depends on normal STL/Portal/CPython
allocation behavior; OOM and whole-extension exception-disabled builds
are separate obligations. The benchmark measures only native selection
out of an already built immutable table, not handler latency or the
Python compatibility crossing.

The local Debian release candidate passed a 420-operation deterministic
Python/native file-lifetime differential (including exact bytes) plus
the shared result snapshot scenarios, failure/claim replay, immutable
content conflict, concurrent independent loans and checkpoint restore
tests. In a sequential lookup microbenchmark that includes canonical path
resolution and the Portal crossing, the median was 20.87 vs 25.79 us
(Python vs native, 500 retained files), and 64.09 vs 26.41 us (5000 files).
This demonstrates the lookup scaling and the small-inventory bridge cost,
not a whole-runtime speed or memory claim.

The selected FF file path was exercised through the installed wheel and
minimal no-HTTP/no-IR extension, including actual shell stream ranges, 220
additional randomized byte intervals, malformed UTF-8 and split-codepoint
preview parity. A local physical capture microbenchmark (warm input,
seven measured alternated samples, includes publication/fsync) gave
14.86 vs 17.95 ms for 16 MiB ASCII and 46.54 vs 30.10 ms for 4 MiB random
bytes with replacement decoding (Python vs native). Thirty short captures
had medians of 0.051 vs 0.086 ms. Native publication additionally syncs
the containing directory and the streamed owner handoff has FF/Portal
costs. Do not infer every I/O operation is faster or claim whole-process
memory savings from these results.

### Direct history tool-result reference handoff

The native history table issues an immutable reference-value pin as part
of a detached tool-result append or rollback receipt. A native snapshot
ledger consumes this pin with typed validation/transfer operations on its
FF owner (the Python effect facade transports only the opaque handle,
not the references or L1 messages). Path/symlink preflight happens before
history publication; the existing conservative transfer disposition and
retirement behavior still apply after commit. Portable ledgers and
noncanonical legacy reference metadata retain an explicit small reference
reader. A rejected delivery restores the exact history predecessor and
its reference ownership before releasing pending delivery references.

### Model-visible output receipts

With the default `context_purpose="tool_output"`, Execution budgets the
result body followed by each declared context in
publication order. They share 5,000 Unicode code points by default.
For both Shell providers, `run_shell.max_output_chars` selects a positive
integer budget for the combined output preview. Omission selects 8,192.
Values above 40,000 are clamped. Execution pins the limit on the pending
call before dispatch. The enhanced provider retains it for session reads
and asynchronous notifications. This never limits process output capture.

The execution service declares these limits in `execution_policies`.
The host selects policies for the mounted owner on each publication and
checks the alias, canonical path and mode. Only a declared receipt budget
may override the invocation limit. The basic file reader also declares
a four-call lookahead for adjacent reads. Its replacement and the scoped
role service receive no lookahead. Detaching restores the basic policy.
These scheduling facts remain outside the frozen model tool definitions.
A provider can put a public plain-text status in `FacetToolOutcome.meta`.
Execution appends it after clipping the body and before any action suggestions.
Keep output and private state out of this field. Effect and retry stay on the receipt.
A spill stores the complete individual body, adds a safe head/tail preview and a
`read_result_snapshot` hint, and binds the reference to the parent tool
receipt. Delivery metadata and recovery guidance stay outside this budget.
Snapshot reads page the original by byte offset without recursive spills.

For instructions that must arrive intact, declare
`context_purpose="prompt_context"` on the descriptor at registration.
Execution pins this choice to the invocation. Result metadata, semantic
kind and message role cannot change it. The receipt body retains its usual
output budget. Attached instructions have a separate aggregate limit of
262,144 UTF-8 bytes per call, including any inline wrappers. Overflow aborts
pending delivery and returns `prompt_context_limit` without publishing a
partial manual. Successful contexts enter history as user messages after
the batch and still count toward the model context window. Asynchronous
observations always use the output budget.

Tool observation producers submit one original string or a list of 1–64
nonempty strings to the same origin-bound port. A list has one delivery
claim and produces one user message with ordered text parts. Each part
gets a separate preview and, on overflow, its own full snapshot.
Plain strings keep the default 5,000 characters. Shell notifications use
`ObservationItem(text, max_output_chars, prefix)` for each session.
The prefix carries delivery guidance (up to 4,096 UTF-8 bytes) outside
the body budget. Preflight counts every prefix and preview. A capture failure refuses the
whole packet and discards any snapshots staged for earlier parts.
The transport accepts up to 16 MiB of UTF-8 per packet and 64 MiB queued.
The execution receipt runs on the event worker before either active-turn
insertion or a background opening. Both routes record the reference in
message metadata for checkpoint recovery and retirement. Only the preview
and lookup hint enter model input. Failed capture refuses delivery so the
producer retains its output. A refused admission discards the staged file.
An uncertain outcome cannot authorize deleting a possibly published file.

### Facet delivery receipts

Each published physical delivery has one reservation in its facet owner's
ledger. Copied callbacks and a queued FF job pin the reservation and its
plugin generation. Only the owner loop advances the Jacquard relation in
`tool_delivery_phase.inc`. The worker receives a detached token for the
physical operation. The Python facade retains the callable on its own loop.

A reservation permits commit or abort. Successful commit permits only ACK.
Failed commit permits only abort. While a callback is in flight, other
actions fail before snapshot checks, file removal or worker submission.
ACK and abort consume the reservation even on failure. The caller receives
the failure and must not replay the physical action. Run
`spec/check_execution_worker.py` from the native tree to check the generated
relation, ordering invariant and three invalid transitions. The native tool
execution driver also exercises callback copies across retirement.

If a consumer drops all callback copies, the last pin probes the generated
relation for the outstanding terminal action. A reserved or refused result
aborts and removes its spill. A confirmed commit releases its receipt by
ACK and keeps its published spill. An in-flight job still owns a pin, so
the action is selected only after its physical completion. The same worker
dispatch and generation fence apply during quiescence. Terminal failures
without a remaining consumer are logged and never replayed.

### Facet file operations

The standalone Portal image binds one logical store per facet. Each
accepted operation owns a private libuv loop and one reply slot until its
terminal poll. At most 32 tickets can be live per authority. IDs never
wrap. The FF source and render jobs move their own data to the worker
pool. Authorization and publication run on the polling thread, through
the same store writer used for delivery. No Python callback runs inside
the service. Closing a busy authority fails. During interpreter teardown
the destructor cancels and joins abandoned work before releasing its
leases. Ordinary calls drive libuv with UV_RUN_NOWAIT.

The existing FileReadPhase and FileReadGuards models apply. Run
`tests/isolated_demo/developer/file_read_models.py` with the pinned TLC
jar, spec directory and Jacquard emitter for `file_read_phase.inc`.
The Portal ticket, cancellation and independent presentation checks live
in `tests/test_native_facet_logical.py`.

Mutations use the same FileJob transport and the FileMutationPhase
relation. For a local file the worker runs observe, plan and commit.
For a protected file the worker stops after planning. FileAuthority owns
the intent, checks the ticket and intent together, and rechecks the store
revision at claim. An unclaimed preparation can be released without an
effect. A claimed intent with a missing host reply has unknown effect.
The host completion cannot be replayed or submitted against another job.
The physical receipt survives plan conversion and is consumed once by
`take_change_effect`. A ticket continues to count against capacity until
that acknowledgement. Run `tests/isolated_demo/developer/file_mutation_models.py`
with the same arguments as the read check and a Jacquard emitter compiled
for `file_mutation_phase.inc`.

### Local process owner

The private Portal image `_pal_execution_process` exports a one-use
`LocalProcess`. FF workers prepare descriptors, spawn the child and collect
output. No worker waits for the child's lifetime. The owner returns a wake
descriptor and deadline or a terminal receipt. A PID belongs to this job
until reaping. Stop requests first check for exit, then signal the process
group at most once. Collection follows reaping. On Linux the worker binds
the cwd directory before spawn so a missing directory is a launch error
and a command exiting with 127 still has a started receipt.

Run `spec/check_execution_worker.py` with the pinned Jacquard tree and TLC
jar for generated phase conformance, safety and negative controls. The
`native_local_process_driver` target exercises launch refusal, normal exit,
timeout, cancellation and abandoned owners under Valgrind. The model checks
ordering. OS behavior and output bytes require the driver and process tests.

## Scheduling a sealed tool batch

Every tool declares whether overlapping invocations are safe. Native specs
require a ToolSchedule constructor argument. Native discovery records must
omit both scheduling fields. The host rejects a second declaration even
when its value agrees with the constructor. Python presets require a
boolean is_parallel_safe keyword, including introspection. Regenerate the
sidecar declaration when this changes. A missing or contradictory field
fails the declaration check or registration. Old plugins need a rebuild.
The scheduling fields stay outside model input schemas.

Set is_parallel_safe=True only for shared lifecycle access when overlapping
any other opted-in invocation, including another call to the same handler,
is safe through delivery settlement. Check shared state, per-call outputs,
delivery tokens and cancellation. A read can mutate a cursor. A write can
be independent. Effect, retry and approval contracts remain separate.

Execution resolves direct and indirect targets against the live generation.
Consecutive eligible calls form groups of up to eight. FF runs at most four
at once and refills on completion. The owner joins all receipts and publishes
and settles in submission order. Unresolved calls, approval paths, transforms
and serial, exclusive or owner-managed routes break a group. Plugin and
channel management can occur inside the same model batch. Later calls resolve
again after the barrier, including after a failed reload. This ordering is
local to the batch. Plugin Hub still owns busy checks across consumers.

On abort the owner preserves the primary fault, folds in pending faults
and aborts each outstanding delivery once. Rejecting a delivery cannot
undo the underlying operation. Any pending applied or unknown effect,
missing effect evidence, or unconfirmed abort makes the aggregate extent
uncertain. Reconcile before replaying a potentially effective operation.

## Ordered local read windows

File authority grants remain sequential. For consecutive direct calls
to the same registered local reader, execution can request up to four
detached file observations from the accepted batch. It passes hints
outside tool arguments. An edit, another alias, invalid input, a nonlocal
target or a required approval ends the eligible run. A hint cannot invoke
a handler, grant edit authority or publish a result.

The local file facet validates each hint against its registered input
model. `FileAuthority.start_sources` runs separate FF source operations
on one libuv loop. Files reported larger than 1 MiB or with zero size
are opened only on their own Invoke when encountered in lookahead.
This size check controls speculation at stat time, not bytes after a
concurrent external file change. The window identifies a source by the
facet generation, turn, model round, position, scope, resolved path and
range plan. Visibility is taken from the current call at claim time.
A joined source is a snapshot at observation time. External changes
between observations and delivery can therefore be visible later.

The Shell provider binds `bind_local_file_tools` once for its local read,
edit and write aliases. All three use the same file authority. Remote
targets keep the worker's delivery and checkpoint protocol. The local
binding retains the published tool descriptors and consent policy.

Use the NativeBootstrap test build to reproduce the source benchmark.

```sh
cmake --build "$build" --target native_read_window_driver native_read_window_benchmark
ctest --test-dir "$build" -R native_read_window --output-on-failure
UV_THREADPOOL_SIZE=4 "$build/native_read_window_benchmark"
```

With a matching installed prefix and model build, also run the file
authority probe and the resident socket regression.

```sh
PYTHONPATH=python PAL_NATIVE_RELEASE_TEST_PREFIX="$prefix" PAL_NATIVE_MODEL_BUILD="$build" \
  python -m pytest -qs tests/test_native_read_window.py
```

The probe seeds outdated snapshots, starts up to four source tickets and
compares serial, ordered and unordered polling. Unordered polling is a
negative control. Its stale count depends on timing. Only compare latency
between runs with all successful receipts. The socket test independently
checks result order, a missing path, an edit and subsequent reads. It does
not measure overlap on its own. Set `PAL_TEST_SHELL_NATIVE=1` with a
prefix containing the matching Shell provider to exercise both providers.
The authority regression removes files after join to detect rereads and
checks that only delivered results grant edit access.

Only an explicitly detached operation with a resolved read or no-effect
classification can enter the next window. Treat unknown targets, control
operations and writes as barriers. Resolve indirect targets again after a
barrier. An effect label alone cannot establish independence.

The benchmark coroutine overlaps FF source jobs on libuv workers. Their owner joins
all receipts before claiming slots in call order. It authorizes, renders
and publishes each read before claiming the next. Deferred reads can
invalidate old snapshots and advance the shared store revision. Concurrent
publication under a previously captured revision can fail even for different
paths. Failed slots cannot grant read evidence. Shutdown during collection
drains outstanding jobs. A rejected delivery stops the remaining claims.
The benchmark uses local result acceptance in place of transcript delivery.

CSV times are microseconds per warm batch. Window 1 runs sequentially.
Each request asks for the first 2000 lines. Size -1 adds 2 ms per worker
read, and -2 runs four reads, a fixture rewrite and four more reads. The
test checks ordered bytes and digests against sequential reads. Timings
exclude setup, final comparisons, model calls and plugin bridges.

The native TLC runner compares Jacquard emission with `ReadWindowPhase`
and checks `ReadWindowGuards` with eight slots plus five negative controls.
The finite model covers join, ordering, receipt eligibility, drain and barrier
safety. Runtime tests separately check classification, duplicate receipts,
all eight-slot permutations and invalidation of stale snapshots. Neither
check establishes independence of arbitrary plugin code.

## Model receipts

Tool result API 3 separates budgeted content from public control text.
Execution validates actions against the mounted generation and compiles
stable follow-ups. History appends eligible hints using the retained success
index. Snapshot recovery, echo and delivery accounting use their own typed
data. See [the receipt contract](../../docs/pal_result_guidance_contract.md).
