# Native resident owner-loop transport

This is the asynchronous transport used by the transitional native resident,
not the fixture's blocking embedded interpreter owner. The same `Resident`
uses the pinned FF executor and Jacquard phase relation in both transports.

The live owner holds the immutable input and response handles. Its concrete
effect types are aliases of `EffectPayloads` with those handles. Offline
readers need only the value declarations in `fixture_contract.hpp` and
`resident_trace.hpp`. They do not link an owner or import the Lease headers.
The receipt relation in `receipt_validation.hpp` is shared. A build with the
pinned headers runs the same receipt cases on both inline values and live
handles. Rebuild C++ consumers together when these internal types change.
The serialized corpus and Portal receipt version are unchanged.

Build the opt-in Portal extension against the selected Pal Python interpreter:

```sh
cmake -S src -B build/native-live -G Ninja \
  -DPAL_NATIVE_BUILD_APP=OFF -DPAL_NATIVE_BUILD_LIVE=ON \
  -DPAL_NATIVE_BUILD_TESTS=ON \
  -DPAL_NATIVE_FF_INCLUDE_DIR=<ff-headers> \
  -DPAL_NATIVE_JACQUARD_INCLUDE_DIR=<jacquard-headers> \
  -DPAL_NATIVE_PORTAL_INCLUDE_DIR=<portal-headers> \
  -DPAL_NATIVE_LEASE_INCLUDE_DIR=<lease-headers> \
  -DPAL_NATIVE_CCTZ_SOURCE_DIR=<cctz-v2.4-source-root> \
  -DPAL_NATIVE_PYTHON_EXECUTABLE=<pal-python>
cmake --build build/native-live --target pal-native-portal-fixtures
ctest --test-dir build/native-live -R 'native_live_' --output-on-failure
```

The fixture target builds the extension, archive calendar driver and
test-only model assemblies and strategy together. The wheel target
`_pal_native_resident` does not include the test-only images.
No runtime configuration or live services are changed by this build.
Use the existing focused live binding and private differential tests
to exercise the transitional mixed host. Public `pal run --native-core`
does not select the extension or the mixed composition.

## Native wheel

The transitional native wheel incorporates the same extension for regression tests.
Set the local header/source roots to the revisions declared in the parent CMake file;
the build requires CMake, a C++20 compiler, libuv and the selected CPython's
development headers, and performs no dependency checkout or service changes.

```sh
PAL_BUILD_NATIVE=1 \
PAL_NATIVE_FF_INCLUDE_DIR=<ff-headers> \
PAL_NATIVE_JACQUARD_INCLUDE_DIR=<jacquard-headers> \
PAL_NATIVE_PORTAL_INCLUDE_DIR=<portal-headers> \
PAL_NATIVE_LEASE_INCLUDE_DIR=<lease-headers> \
PAL_NATIVE_CCTZ_SOURCE_DIR=<cctz-v2.4-source-root> \
python -m pip wheel . --no-deps --no-build-isolation -w <wheel-directory>
```

Lease is also required by the minimal resident, where stable owner
cells bind a single exclusive access lineage. For the optional native
L1 base-record pilot, also set `PAL_BUILD_NATIVE_HISTORY_PAYLOAD=1`;
nlohmann-json 3.11+ and PCRE2-8 development headers/library are required.
The selected build interpreter generates the portable oracle's Unicode
character classes; runtime redaction is native. This builds and packages
the core IR library beside the Portal extension. At runtime the separate
`PAL_NATIVE_HISTORY_PAYLOAD_PILOT=1` selects native cut/run and base-record
and streaming-round authority together; an unavailable declared round
or payload feature refuses explicitly. See the
[history migration](../history/README.md) for its limitations.

The immutable native Execution route table is included in every rebuilt
native extension. `PAL_NATIVE_EXECUTION_PILOT=1` selects this route index
at native bootstrap, independently of the history and HTTP pilots.
The declared capability is `EXECUTION_ROUTES_ENABLED=1`.
`PAL_NATIVE_EXECUTION_GATE_PILOT=1` additionally selects the separate
host-lifetime FF/libuv lifecycle gate and requires
`EXECUTION_GATE_ENABLED=1`. It uses typed Portal ticket receipts, a
native owner lane and no Python acquisition pool worker.
`PAL_NATIVE_EXECUTION_REGISTRY_PILOT=1` also selects native revision
publication and binding withdrawal on that same lane, requiring
`EXECUTION_REGISTRY_ENABLED=1`. It checks a mount at the guarded
ticket grant rather than issuing a second liveness command.
`PAL_NATIVE_EXECUTION_WORKER_PILOT=1` additionally selects native
compatibility-worker claim, cancellation and joined settlement, requiring
`EXECUTION_WORKER_ENABLED=1`. Python callbacks remain on their actual
executor; the same FF lane pins the admitted parent ticket until it
accepts the actual executor-completion receipt.
`PAL_NATIVE_EXECUTION_RESULT_PILOT=1` also selects immutable native
result policy (requiring `EXECUTION_RESULT_ENABLED=1`): typed effect,
result-kind and failure-retry decisions, including both authored
output-validation branches. It shares the Prompt IR Effect enum.
`PAL_NATIVE_EXECUTION_OUTPUT_PILOT=1` adds
`EXECUTION_OUTPUT_ENABLED=1` for code-point output geometry, exact
delivery-span projection and immutable metadata selection. Snapshot
file ownership is unchanged.
See [Execution routing and lifecycle](../execution/README.md).

Install the resulting platform-specific wheel into an isolated interpreter for
verification. Native public launch now requires the independent bundle,
not this extension. It uses the exact executable in the CLI interpreter's
installation scripts directory; it does not search PATH, load the extension,
or fall back to the old mixed host. Install the standalone
bundle with `cmake --install <build> --prefix <venv> --component NativeBootstrap`.
Public run always requires this bundle. A separate legacy installation owns
Python rollback. The transitional
receipt contract is version 2; rebuild ABI-v1 native extensions before
using the private comparison fixtures. Optional native HTTP requires
`PAL_BUILD_NATIVE_HTTP=1` at wheel build and `PAL_NATIVE_HTTP_PILOT=1` in
the explicit private fixture (see [transport build and gates](../transport/README.md)).
Neither wheel changes a running process or its selected runtime configuration.

## Checked Python edges in the standalone host

The role guard and artifact metadata images export their Portal definitions
through `portal_image.hpp`. Keep registration and method signatures in the
corresponding Portal declarations. The checked sink builds CPython heap types,
owns the receiver and translates failed conversions into Python errors.
`python_receipts.hpp` and the domain converters supply the shared codecs.
The optional mixed regression extension uses `mixed_receipt_converters.hpp`
to expose the same receipts through its existing Python backend.

The physical queue binds each free function in
`bootstrap/human_queue_import.def` to a typed `CheckedPython::Binding<Symbol>`.
The binding owns one callable and accepts values. Portal resolves the symbol
and selects the overload from the declared signatures. Adding an import needs
a declaration and converters for its value types. A call frame holds all
converted arguments through vectorcall and receipt conversion. The caller
holds the GIL for the whole operation, including destruction of the frame.

A Python completion function owns its native reply port through a capsule.
The first attempt consumes the port before conversion, including on a
malformed receipt. A second call returns false. A retained function cannot
settle a later call. Failure to obtain a receipt is handled by the original
reply owner. The queue driver exercises duplicate, malformed and delayed
callbacks across repeated mounts with `--queue-receipts`.

A missing result retains the Python error for the boundary to consume. Check both conversion failures and Python exceptions
before interpreting any result as a valid empty queue or successful receipt.
Resolve required hooks before opening a provider. Release Python references
before retiring the interpreter on its owner thread.

An observed ingress refusal fails the operation even when the provider joins
cleanly. A failed or missing delivery receipt, failed provider stop or live
generation prevents clean retirement. Exercise these separately with
`test_optional_python_physical_edge` in
`tests/isolated_demo/developer/test_native_python_channel.py`. Set
`PAL_NATIVE_RELEASE_TEST_PREFIX` to a private installation for the
`installed-image` cases. The test copies the fixture into a temporary
directory and selects the installed Python package and native image.

## Contract

`live_session.hpp` is the C++ owner transport. `live_export.def` exports it via
Portal (`LiveSession(queued_users, queued_events, owner_work, persistence_required)`
explicitly selects source/dispatch and durable versus transient ownership),
and the native effect and owner-work contracts define the terminal algebra.
The FF thread never enters Python. Current live extensions declare
`NOTICE_VALUES_ENABLED=1`, `EFFECT_VALUES_ENABLED=1` and
`OWNER_VALUES_ENABLED=1`. The owner-loop adapter selects those capabilities
once at construction. The JSON transport (`detail/effect_wire.hpp`) remains
an explicit legacy/isolated adapter, not a retry route.

* `post_user` and `offer_background` transfer ingress only on `queued`.
  A duplicate chat identity pending or currently leased returns `duplicate`
  without consuming another queue slot or transferring its binding reference.
  Background offers reserve both their decision and possible joined receipt
  before transfer. They are refused explicitly if native admission loses.
* `wake_fd()` is borrowed, read-only, and owned by the session. On readiness the
  owner calls `drain_values()`; it must not read or close the descriptor itself.
  The owning `NoticeBatchValue` carries detached typed operation inputs and
  lifecycle receipts, never callbacks or borrowed FF state. Portal projects
  it directly to the existing owner-loop notice schema. Both drain formats use
  the same business-owner exposure/credit commit. The resident transfers
  owning notices through a bounded, startup-allocated FF SPSC ring; the
  consumer stages detached values and clears the wake before acquiring new
  publications, rather than sharing a mutable mailbox. Failed encoding
  preserves the staged batch and re-notifies the descriptor. One atomic
  transport credit protects each outstanding effect/owner-work transfer,
  and FF's close gate fences producer lifetime before abandonment. Python
  compatibility timer workers marshal their operations to the business
  owner before touching its private receipt tables.
* A notice of type `effect` contains `attempt`, `operation`, `owner` and `args`.
  The arguments are the same ordered operation schema as the isolated effect
  port. A unique `attempt` identifies the exact issue, independently of the
  resident ticket (a known close retry reuses its ticket).
  `complete_effect_value` accepts an owning tagged terminal, validates the
  exact pending operation and exposes one FF receipt; an unknown or duplicate
  attempt is inert. Bad authored terminal values are explicit uncertain faults,
  not replay. Close keeps memory settlement and durable point independent.
* `preflight` or `generate` may return typed `needs_compaction` advice with
  target input and reserved output budgets. The resident issues `compact`
  with the round ordinal, budgets and its limit decision. The owner installs
  via the real Memory operation or returns a bound failure explanation.
  The native turn never accepts a draft from a compact-required generation.
  Terminal budget/provider failure is a separate typed result with a bound
  explanation; neither failure nor preview can publish a provider draft.
  The terminal `Reply` accepts either an ordinary reply receipt or a distinct
  stream update receipt.
* `cancel` identifies the original lease and effect sequence. The owner joins
  the matching coroutine, abandons any unaccepted draft of that generation,
  and returns its actual terminal. A stop after Accept does not cancel the
  accepted batch's execution.
* `background` carries the decision or joined teardown for the original
  observation reference. `changed` coalesces native view-change notifications;
  it does not carry admission authority. `stopped` follows native loop exit.
* `schedule_timer(reference, delay_ms)` transfers a bounded one-shot deadline
  into the same native FF/libuv loop. Positive decimal identities never repeat;
  the monotonic delay is a nonnegative decimal integer. A `timer` notice gives
  the exact disposition (`due`, `cancelled`, `shutdown`, or `unavailable`).
  Cancellation has its own coalesced wake capacity even under ordinary ingress
  saturation. `ack_timer(reference)` releases the exposed receipt slot when the
  owner starts or withdraws its callback; a slow owner cannot accumulate
  unbounded due notifications. Duplicate and unexposed acknowledgements fail.
* With owner work enabled, `notify_sources()` coalesces producer wakes, and
  `post_owner_event(reference, kind)` transfers an original owner-local event.
  `owner_work` notices carry exact attempts for `scan_sources`, `dispatch_event`,
  and `timer_callback`. Scan/derived capacity is reserved before transfer;
  a dispatch may retry only an unconsumed user reference. `complete_owner_value`
  accepts one typed terminal for an exposed attempt and checks the declared
  capacity, disposition and event reference domain. The native lane orders
  callbacks with ordinary handlers, retains raw-user priority and returns
  unissued refs with `discard_owner_event` / `discard_timer_callback`.
* `claim_control(reference, kind, origin_attempt)` transfers an exclusive
  control request; `control_claim` returns an exact lease or refusal. The
  origin attempt identifies a calling owner handler, so it is not mistaken
  for competing work. A control dispatch selected after source discovery can
  claim its context-change/idle-operation hold despite a later producer wake;
  known queued users, active turns, and incomplete discovery at dispatch still
  refuse admission. Background/maintenance claims do not inherit this ordering.
  Later source work is retained and scanned after the dispatch; this is a guard
  on the existing ownership relation, not a second transition authority.
  `release_control` accepts only the exposed lease, uses
  its own capacity through quiescence, and returns a matching release receipt.
  The view includes the exact control hold and meaningful admission revision.
  Reset reserves quiescence before interrupting the live turn, can withdraw a
  waiting claim, and releases with an explicit committed-reset disposition.
  Temporary turns hold an independent native slot and use a transient session.
* `request_stop()` stops ingress without waiting for owner effects; keep serving
  the mailbox until `stopped`, then `join_json()` returns the native drain.
  Owner destruction without explicit join diagnoses lost issued effects and
  joins the native worker rather than waiting for a vanished interpreter.

The historical mixed-host test adapters live in
`tests.legacy_host.native_bridge.NativeResidentBridge` and
`tests.legacy_host.native_effects.NativeRoundEffects`. The first integrates the wake
descriptor with the owning asyncio loop. The second retains original events,
delivery bindings and private prepared generation handles while calling the
historical prompt, model, Execution, Memory, history and channel owners.
These adapters ship only in the checkout. The installed resident uses
the standalone bootstrap and never imports the test host.

`NativeTimerScheduler` implements the existing `TimerScopePort` contract over
native deadlines. With `NativeEventOwner` enabled the resident schedules each
callback invocation itself on the unified owner-work lane; the Python scope
holds only the callable and incarnation guard. The earlier timer-only transport
retains a serial receipt-consumer FIFO for isolated compatibility tests. Neither
uses a Python clock, deadline heap or polling. Bridge join settles all transferred
references and already-started owner effects before disposing business services.

The tests use the actual Portal extension and pinned native kernel. They
exercise real production effects with offline provider frames/tool responses,
as well as controlled asynchronous owner boundaries, actual host bootstrap,
package observations and joined shutdown. The Linux `benchmark_runtime.py`
script runs private, separate Python and native installed-wheel residents using
the same offline stub and checks responses and durable points. It reports
resident-process metrics only. `check_roundtrip.py` verifies startup, native
client delivery, joined stop and durable history across Python -> native ->
Python in one newly provisioned private runtime. Use a short `TMPDIR` on
Unix so the private socket fits the platform path limit. The strict isolated
differential harness remains separate and still reports mismatches; the
13-case observable projection matches. See [REPORT.md](../REPORT.md) and
[MIGRATION.md](../MIGRATION.md).


The immutable Execution catalog adds `EXECUTION_CATALOG_ENABLED=1`
and `ExecutionCatalog`: exact generation build receipt, normalized
visibility selection, typed single projection lookup and provider batch.
It is available in the minimal live extension without HTTP or History IR.
It owns compiled schema data, not callbacks or new invocation authority.
The Python model path caches one immutable decoded provider view per
requested generation instead of decoding unchanged schema every round.


`EXECUTION_RANK_ENABLED=1` exports `ExecutionSearchRank`, an immutable
generation-local index of prepared token facts. Keyword and domain
operations take the typed visibility selection and return ranked aliases,
scores and evidence; no callback or sidecar payload is transferred.


`execution_logical.def`, `execution_logical_methods.inc` and the self-contained
`execution_logical_converters.hpp` are also exported verbatim by
`scripts/export_file_core.py`. The Shell standalone Worker compiles these
same Portal members, reducer and Lease cells on its own FF lane. This shares
file-grant policy without embedding a resident or sharing cross-process
addresses. Standalone builds include the exported `native/include` and
`native/detail/atomic` directories alongside the execution headers. The
export contains the same transfer utility for ordinary toolchains and
the optional Limited C++ build. Numeric codes 8/9/10 add allocation failure, indeterminate accepted
work and unavailable infrastructure; existing codes 0–7 are unchanged.
The standalone lane can quarantine accepted STL failures. This does not
make all linked resident code exception-free or migrate Python file I/O.
The rebuilt checked resident passed its 198 logical/file contract cases;
the registry lifecycle additions passed 18 cases, and architecture/typing
ownership checks passed 129 cases. The paired Shell checkout additionally
checks both DSO import orders and standalone grant/reference parity. These
are local development results, not a release or runtime activation.

`EXECUTION_FILE_REGISTRY_ENABLED=1` adds the shared file registry to that FF
lane, using the same logical StorePool. `NativeFileRegistry` is its typed
codec; it retains no Python revision, live, staged or retirement map.
`FileRegistry(native_registry=...)` retains the existing synchronous handler
while native tickets freeze each running scope's exact
revision/store. Sync validates a complete candidate before publication;
retired result/operation identities cannot return. Finish consumes one exact
ticket and stages only the actual returned proof. Scope closure refuses a
running handler. `file_registry_phase.inc` and its guarded TLC model check
frozen execution, closure and no resurrection; removing the freeze guard
must produce a counterexample. This is not a proof of file-system atomicity
or migration of the remaining Python file I/O implementation.

`EXECUTION_FILE_REGISTRY_SCOPE_ENABLED=1` adds a Portal callback scope which
reuses the FF lifecycle gate and its generated ticket relation. The callback
runs on the calling Python thread, outside the owner lane, after the FF
via/awaitable grant. A native pin spans the whole callback, including raised
exceptions and exact release; modern `FileRegistry` has no Python RLock.
Waiting admissions and ordinary queries cannot consume the release's separate
reserved receipt or its prebuilt FF task. Recursive scopes are explicitly
refused. The caller's original Python exception survives the temporary GIL
handoff. Native owner shutdown must retain that pin until physical return.
The checked gate catches root-lineage address aliasing; the scope's contained
registry therefore has independent stable storage. Accepted node failure
poisons the owner before publishing its failure receipt. The finite scope
model checks the caller pin, release credit, physical join and failure order;
removing each corresponding guard has its own counterexample. The real
standalone fixture additionally injects permit, notice and node allocation
failure and races an active/queued callback with shutdown. Existing file CAS
stripes and synchronous filesystem work remain separate migration work.

The paired Shell development build passed all 107 CTest entries and its
227 Worker cases (2 explicit skips), plus 277 Host cases (1 skip), including
both DSO import orders and a real packaged native host round. The rebuilt
checked resident's file/logical suites passed 207 cases; the actual
exception-disabled Execution gate driver, 103 strict typing targets and
129 architecture/typing ownership cases passed as well. Checked and
ASan/UBSan scoped-call fixtures passed. Unsuppressed checked Valgrind reports
0 errors and 0 definite/indirect/possible loss; 200 bytes in 2 blocks remain
reachable in Lease's process-lifetime registry. These results are against
the development checkout; unrelated concurrent history/model changes are
not part of the file-scope source export or its acceptance claim.

The rebuilt checked resident and shared file suites passed 207 cases,
including the existing file contracts through the new FF registry. The
actual registry driver builds/runs with exceptions disabled; all 103 strict
contract typing targets passed. The standalone lane also tests quarantine
after a partially accepted registry mutation. These are scoped development
checks, without changing a live runtime.

`EXECUTION_FILE_COMMIT_ENABLED=1` adds the shared byte-exact UTF-8 CAS port.
Inside an admitted native file scope, the existing file tools select this
port after any explicitly supplied protected host commit port. Native
requests contain owning path/content bytes; an FF via/awaitable job retains
the stable state and sole Lease writer until libuv's physical after-work
callback. Blocking filesystem calls and the cooperating process lock run
on libuv's backend, never on the FF owner. The existing full-call scope pin
prevents shutdown from releasing the lane while that backend is outstanding.
Python's 256 RLock stripes are created only by the reference path, whose
implementation remains available for the explicit oracle.

The native backend preserves exact BOM/newline bytes, preimage revalidation,
existing file mode, temporary fsync, atomic replacement and POSIX directory
fsync. Typed receipts retain `applied` immediately after successful rename
and `directory_synced` immediately after successful fsync, including later
cleanup failures. The Python codec preserves stale-preimage errors and
applied/non-retryable durability receipts; a later lock/cleanup failure uses
`FILE_COMMIT_CLEANUP_FAILED` with the same applied fact. This cooperative
CAS does not protect against arbitrary writers that ignore the advisory lock.

The canonical pure backend driver builds and runs with `-fno-exceptions`;
it covers exact bytes, modes, invalid UTF-8, missing parents, temporary
cleanup and two competing processes. The paired Shell fixture injects real
native write/fsync/close and queue rejection, and withholds the physical
completion callback while querying the responsive FF owner and closing it.
The exact generated FileCommitPhase relation, bounded effect/join guards and
an unsafe early-join mutant pass their expected TLC checks. These finite
models do not prove an arbitrary filesystem implementation or crash recovery.

The checked resident's selected file/logical and new codec suites passed
175 cases; 104 strict typing targets and 129 architecture/typing ownership
checks passed. The paired Shell Worker and Host regressions passed 227
(2 skips) and 277 (1 skip) cases. ASan/UBSan fixtures and unsuppressed
checked Valgrind pass; Valgrind reports 0 errors and no definite, indirect
or possible loss, with the existing 200-byte Lease registry reachable.
Read/edit formatting, remaining Python thread-pool adaptation, protected host
I/O boundaries and other application Future/FFI ownership remain migration
work. STL allocation still has a contained legacy exception boundary;
compiling the pure backend driver does not establish exception-free linked
service allocation. Windows durability and locking changes are unverified
by these POSIX checks. No production activation or remote release is implied.

`EXECUTION_FILE_IO_ENABLED=1` adds read/stat/parent-creation operations on
that same scope and owner. CAS and observation jobs now share one FF
via/awaitable backend adapter. Each operation still has its own generated
topology and guarded model. The read buffer grows with checked nothrow
allocation; a read, growth or close failure drops its partial bytes rather
than publishing a successful prefix. Invalid UTF-8 retains the failing
chunk only to reconstruct the public UnicodeDecodeError. Metadata and
mtime come from the opened descriptor, and special files are refused before
read; the POSIX FIFO test proves an unpaired FIFO cannot block the backend.

The resident's local read/edit/write/state capability path now enters this
scope through NativeLogicalState and the shared NativeFileOperations codec.
The standalone NativeFileRegistry uses that same adapter. Ports exist only
inside the admitted calling-thread callback and are restored on return or
exception. A configured protected host commit port still takes precedence.
The ordinary reference backend retains its original direct filesystem path;
missing native capabilities fail explicitly. Paired Shell requires
FILE_IO_VERSION=1 in addition to its registry/CAS versions.

The canonical backend driver builds with actual exceptions disabled. Native
fault injection covers state allocation, first buffer/growth refusal,
submission rejection, metadata failure, failure after one successful read,
close failure, the cancelled-before-work callback contract, and withholding
physical completion while the FF owner responds and close waits. Repeated
success after each refusal checks that bounded receipt capacity returns.
The generated relation and read-result/physical-join guards pass TLC; early
publication and partial-error publication mutants each produce the expected
counterexample. Those read models do not prove arbitrary mkdir or OS effects.

The actual checked resident passed 183 selected file/logical/local-host/app
tests, including local capabilities and standalone-style registry rounds
with Python Path.open forbidden. Strict typing covers 106 files and the
architecture/typing suite passes 129 cases. Paired Shell passes 113 CTest
entries, 227 Worker cases (2 skips), and 277 Host cases (1 skip, 159.31s).
Three ASan/UBSan fixtures pass. Unsuppressed checked Valgrind for both I/O
and the refactored CAS reports 0 errors and no definite/indirect/possible
loss; each retains the existing 200-byte Lease process registry.

A local hot-cache full-registry read measurement (100 samples after 10 warmup
calls; one line; 1 KiB/64 KiB/1 MiB) observed reference medians of
96/191/1631 us and native medians of 241/453/2928 us. This intermediate
path pays multiple synchronous ABI/owner/backend round trips and still uses
Python text algorithms; it is not a speedup claim. The current full Runtime
DSO has 1,242,564 ELF text bytes, including all other Runtime components.
The remaining work includes aggregating those calls, moving read/edit/write
algorithms and removing application Future/FFI ownership and thread-pool
compatibility. Only the FF owner is nonblocking here: the synchronous ABI
caller still waits. Path resolution, protected helpers, Python decoding and
presentation remain boundary work. Directory-creation failures conservatively
report attempted parent effects; this does not grant broader permissions.
Mixed STL/Lease allocation boundaries and Windows validation remain gates;
these are local development results without runtime activation or release.

`EXECUTION_FILE_READ_ENABLED=1` adds the native read-view operation used by
both resident local capabilities and the standalone registry. Python validates
the tool input and decodes the returned presentation envelope; native code
owns the content digest, Unicode line splitting, clamped range planning,
visibility suppression, numbered text, character-indexed delivery spans and
read publication. The original Python renderer remains the explicit reference
backend. Missing read capability is refused, not replaced by that renderer.

One synchronous Portal call starts two owning FF via/awaitable jobs: observe
and index the file, then render after the owner queries the exact observed
digest's grants. Both jobs use the shared physical I/O completion relation.
The parent read workflow is generated by Jacquard from file_read_phase.inc.
Its TLA topology is emitted by Jacquard; FileReadGuards extends that generated
Next relation with physical completion, caller-pin and revision conditions.
It contains no duplicate handwritten transition table. The guarded check and four independent early-join, stale-authorization,
failed-proof and retired-Store mutants pass their expected checks. A failed
workflow may enter Refused during backend work, but its receipt still waits
for physical completion and keeps the full caller pin.

Each logical Store now has a nonwrapping revision. Authorization captures
that revision; publication rejects a changed or retired Store and returns no
spans. Successful snapshot publication prepares its map node before any
mutation and then performs only erase/node insertion. Preparing or installing
restore candidates retains its existing one-use behavior, and installation
changes the revision. Deferred reads only invalidate genuinely obsolete
authority; a successful full direct read retains the prior snapshot semantics.
No new read grant exists until its delivered result is committed as before.

The new pure backend driver builds with actual exceptions disabled. The FF
fixture injects source/render/line-index allocation refusal and a GNU STL
publication-node allocation failure; all leave the Store revision unchanged
and bounded reply capacity reusable. It withholds the second physical
callback, changes authority or retires the Store and proves publication is
rejected without spans. The same held callback proves the owner responds
while close waits for the admitted read. Exact parity covers BOM, all splitlines boundaries, CRLF,
astral Unicode, NUL, multi-range/partial visibility and arbitrarily large
positive offsets. The parity suite includes 100 seeded random combinations.

Acceptance with the actual checked resident passes 242 selected file,
logical, snapshot, local-host and Runtime bootstrap tests. The native read
suite passes 39 cases, including the seeded parity loop and a modern-path
check with Python hash/coverage algorithms forbidden. Strict typing covers
107 source files; architecture/typing tests pass 129 cases. Paired Shell
passes 116 CTest entries, 227 Worker cases (2 skips) and 277 Host cases
(1 skip), including both DSO import orders executing read-view operations.
Checked read fixtures and two ASan/UBSan cases pass. Unsuppressed Valgrind
reports 0 errors, no definite/indirect/possible loss, and the existing
200-byte Lease registry still reachable. The installed native component's
profile and 14 file cases, plus six explicit-oracle cases, pass. The resident
was rebuilt after concurrent history declaration changes; its new restore
stamp capability and private Runtime bootstrap were tested together.

The existing scalar SHA-256 primitive was extracted to a shared allocation-free
header rather than duplicating it. Its prior edge C++ contract checks and
19 verifier cases still pass, and read digests match Python hashlib. These
are functional checks, not a cryptographic certification or crash proof.
The full Runtime DSO currently has 1,313,524 ELF text bytes. A local hot-cache
whole-registry read benchmark (100 samples after 10 warmups, one line) measured
reference/native medians of 101/110 us at 1 KiB, 194/496 us at 64 KiB and
1635/6400 us at 1 MiB. Small-file owner/ABI overhead fell from the previous
241 us observation, while larger files remain slower and need SHA/scanning
profiling. No general speedup is claimed. Edit/write algorithms, remaining
sync caller/thread-pool and Future/FFI coordination, host boundaries, linked
exception-disabled acceptance and Windows checks remain migration work.

`EXECUTION_LOGICAL_ENABLED=1` adds typed logical store operations to
the existing ExecutionGate owner lane. The Python adapter routes
portable envelopes through typed value receipts; store and restore
candidate identities are distinct types. All logical maps and visibility
are owner-local, including temporary-turn stores.

For a certified native model terminal with tools, the typed Accept receipt
can carry the immutable response pin. Portal validates the capsule and
builds the existing `Batch` effect's ordered identity vector directly
from the sealed IR. It declines invalid capsules as an uncertain effect
fault. The boundary capability `NATIVE_BATCH_PIN_ENABLED` selects this
receipt before transferring the work; compatibility batches retain the
explicit ordered-ID DTO and the same FF transition relation.


`EXECUTION_FILE_TEXT_ENABLED=1` moves mutation text planning to the shared
native file core. The resident and standalone registry both use the same
exact-match/overlap planner, Unicode line mapping, transformed inheritance,
content digests and unified diff implementation. Popular-line suppression,
matching ties, context grouping and unterminated line output preserve the
existing difflib contract. Python validates tool input and formats the report
DTO; the explicit reference backend retains its former algorithms. Modern
paths require the new capability and do not fall back to those algorithms.

Each plan runs as owning State under the shared FF via/awaitable adapter and
a real Lease writer. It reuses Jacquard's generated physical-job relation;
there is no new independent state transition table. Only physically joined
work publishes a result. All algorithm workspace and output growth use
checked nothrow allocation, and a failed job discards every partial payload,
edit index and proof range. The pure driver builds with actual exceptions
disabled. FF tests enumerate allocation refusal points, inject submission and
cancel-before-work refusal, and withhold the physical completion callback
while the owner responds and close waits. Planning performs no file effects
and grants no authority. Creation prepares the plan before parent effects.

Native plans are computed before the existing exact-preimage CAS or protected
host commit helper. The snapshot update uses the prepared digest and line
count; actual delivery/ACK still decides the new read authority. The C++ plan
is a transient value, not a replacement for the logical Store. Python still
orchestrates preimage validation, commit dispatch and final DTO publication;
aggregating those phases, removing synchronous caller/thread-pool waiting,
Host file boundaries and the other ownership gates remain unfinished work.

### Native model settings persistence

The live Portal extension requires SQLite3 development headers and
library, version 3.24 or newer. Its identity repository uses the existing
`pal_personas` and `user_preferences` tables; the complete native model
host (IR + HTTP + live Portal) also uses `pal_runtime_settings` directly.
No additional database or schema migration is created. CMake's standard
`SQLite3_INCLUDE_DIR` and `SQLite3_LIBRARY` overrides select a locally
prepared dependency. For wheel builds the corresponding optional
environment variables are `PAL_NATIVE_SQLITE3_INCLUDE_DIR` and
`PAL_NATIVE_SQLITE3_LIBRARY`.

The model owner opens the existing database on its FF lane and accepts
typed read, write, selection CAS, and atomic settings-batch values. SQLite
operations are synchronous cold effects on that lane; the Portal caller
does not own the connection. The active ID comparison and both model
selection writes execute in one SQLite transaction. The legacy
`llm:settings` plugin port still supports its existing transaction
spelling by collecting detached read expectations and writes, then
committing one native batch. Native failures carry SQLite status, cleanup
status and write extent. A failure with unknown commit extent is not
reported as rollback success.

### Native startup runtime configuration

The live Portal extension and independent resident-owner configuration
build require toml++ 3.x headers (header-only, no TOML shared library).
Set `PAL_NATIVE_TOMLPLUSPLUS_INCLUDE_DIR` to a local include directory
containing `toml++/toml.hpp`, either as a CMake cache variable or the
wheel-build environment variable. The build never downloads dependencies.

`pal_native_config` is compiled with `-fno-exceptions` and
`TOML_EXCEPTIONS=0`. The typed schema is
`include/pal_native/runtime_config_fields.def`; it declares persisted
keys, native types and defaults and also generates the Portal output
converter. Native bootstrap loads the file before composition. Missing
configuration uses the declared defaults; malformed or unreadable
configuration has an explicit receipt and warning. Field normalization
reports refused values and dropped schedule entries. Scalar conversion
and URL/schedule normalization preserve supported legacy inputs;
nonfinite or unrepresentable numeric values and non-scalar values for
text fields are explicitly refused rather than silently manufacturing
data. The original portable loader remains available for setup and
independent legacy parity tests.


`EXECUTION_FILE_CANCEL_ENABLED=1` connects admitted file operations to their
scope's FF flow_controller. The native registry retains that FF handle with
the running operation identity, and releases it at finish. Cancellation does
not create a second business cancellation flag or executor. Its libuv hook
requests uv_cancel; FF's flag remains authoritative. The adapter preserves
FF's retained lifetime and exactly-once resume, and defers its continuation
until the real after-work callback. End collects the owning result directly,
so a later cancel-sensitive flow node cannot discard an applied CAS receipt.

A cancelled observer/planner publishes no bytes or delivery spans. CAS returns
the actual applied, directory_synced, work_started and original I/O status
alongside the FF cancellation kind. A cancellation request cannot undo a
replacement. The Python codec reports applied writes as DO_NOT_RETRY; work
which was never started remains distinct from an admitted uncertain effect.
Mkdir cancellation retains whether backend work started and conservatively
reports possible parent effects. The new receipt layouts require paired
native/Python artifacts; they are gated by the new capability, without an old
layout or Python implementation fallback.

The FF controller's published control-block size/alignment is reserved before
constructing its handle. This avoids the generic lite_ptr constructor's
throw-on-refusal path in exception-enabled images. Refusal returns a typed
allocation error before callback admission, and a following scope still runs.
The native fixture covers that refusal, pre-cancellation, read/render/text and
I/O cancellation, already-applied/synced CAS, identity mismatch, duplicate
cancel, and a withheld physical callback while close waits. It reuses the
Jacquard-generated job/CAS topology; added guards verify physical join and
monotonic applied/durability receipts, with two independent unsafe mutants.

Registry cancellation targets a currently admitted operation. An accepted
request acknowledges the FF signal; the original operation receipt decides
what actually completed. It is not a guarantee of immediate interruption or
rollback. Scope admission queued behind another compatibility callback, Python
asyncio task cancellation, noninterruptible backend calls and replacement of
the compatibility callback/thread-pool orchestration remain migration work.


## Private process comparisons

Set `PAL_NATIVE_CATALOGUE_LEGACY_ROOT` to an independent clean Python
checkout at `27874658`. Set `PAL_NATIVE_MODEL_BUILD` to the directory that
contains the private `pal-native` binary or install the bundle in the CLI
prefix. Run these scripts with the development interpreter.

- `benchmark_runtime.py --workload sse --messages 100` measures the two
  resident processes with identical local HTTP fixtures. The stub workload
  emits one text delta over the same transport. Each process has a separate
  freshly initialized root. Compare the settled text history before using
  timing samples. Python and native load different plugin sets.
- `benchmark_runtime.py --workload read-file --messages 25 --no-builtins`
  mounts the native execution provider and disables the pinned first-party
  plugins in both roots. Every turn performs a read of the same temporary
  file and a second request. The first receipt must include the marker.
  Later receipts must confirm that the range is already in context. The
  report retains both histories and checks call identity, visible results,
  final replies, request count and stable aliases. Compare the recorded
  request sizes and aliases before interpreting latencies. The two
  residents still have different built-in tool contracts and system prompts.
- `benchmark_runtime.py --workload sse --native-execution` mounts the same
  provider for a text workload without invoking a tool.
- `benchmark_runtime.py --memcheck --workload read-file --messages 3` runs
  just the private native process under unsuppressed Memcheck. Use
  `--workload sse` without `--native-execution` to measure the independent
  text path. Inspect the printed directory's `native/memcheck.log`. A
  failing Memcheck status remains a failure even after a clean checkpoint.
  A completed workload emits a JSON report including `memcheck_passed` and
  provider request counts, sizes and tool aliases. A failed memory check
  exits with status 91. Timing and Memcheck runs both check the declared
  aliases and request count, including warmup and each tool follow-up.

  On Linux the harness samples executable mappings at the end of the
  native workload, after timing and before terminating the private child.
  It writes `native/loaded-images.json` with SHA-256 digests, checking the
  mapped device and inode against each open file. The loopback fixture
  requires its actual model assembly, strategy, codec, host and IR.
  The standalone text path refuses a mapped Python runtime. The tool
  path requires the language image. Neither accepts the transitional
  resident extension. A snapshot cannot prove what was loaded and
  unloaded earlier in the run.

  The JSON includes loss totals in bytes, error counts and suppressions.
  Missing or repeated summary fields invalidate the evidence. Reachable
  allocations are reported separately. Any suppression, error or definite,
  indirect or possible loss fails the resident check.

  When the executable maps Pydantic Core, the harness also runs an
  independent isolated Python process with the same extension and the
  same Valgrind options. It builds a constrained string model without
  importing Pal. The installation path and extension hash must agree.
  Inspect `native/pydantic-memcheck.log` and `pydantic_baseline` for the
  comparison. Records match on loss kind, byte and block counts,
  allocator, first frame offset within the page and all contiguous
  relative extension frame offsets. Each baseline record can match at
  most once. This identifies reproducible allocation patterns only.
  Matching records remain in the original report and still fail the gate.
- `check_roundtrip.py` and `check_roundtrip.py --first-native` alternate
  three processes. In the private root only, the fixture imports v1
  offline, stages the current SQLite memory declaration and exports to
  a distinct directory before a legacy restart. The original mapped
  journal stays archived. The full decoded checkpoint must match before
  the next process starts. Never open an authoritative mapped root with
  a legacy reader that cannot identify it.
- `check_foreground_shutdown.py` checks interruptions before response
  headers and after preview. A dropped response must retain an uncertain
  effect and report an unclean drain. These checks only signal children
  created by the fixture.
