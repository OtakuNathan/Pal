# isolated_demo experiment report

Status of the `pal-native-demo` driver as implemented in this module, and the exact
checks that were actually run. No measurement below is extrapolated, and no scenario
result is reported that was not executed in this worktree.

## External behavior and Python dependency footprint follow-up

The strict trace comparison is unchanged. The separate `observable` command
uses the validated reader and compares the explicitly documented public
projection; it is not a whole-runtime equivalence verdict. Re-reading the
13 previously validated fixture pairs and rerunning `priority_and_barriers`
after correcting the fixture's interjection semantic kind produced **8 matches,
5 differences** on this projection. The original strict matrix remains
13 DIFFERENCE. The five remaining projection differences are `stop_before_accept`
(checkpoint), `stop_after_accept` (close extent), `revoked_tool` (tool/reply/history
and termination), `outbox_rejection` (termination/history), and `transport_loss`
(tool/history and termination). The old reference does not expose the actual
original routing handle, archive metadata equivalence or live presentation timing;
these are explicitly outside this projection. No resident business behavior was
changed by the projection or by the fixture-only interjection correction.

Local import PSS was measured using the integrated installed wheel's private
CPython 3.13 interpreter and `/proc/self/smaps_rollup`. Each independent import
started a new interpreter; shared dependencies mean these increments cannot be
summed. No live provider requests were made.

| Independent import | Increment in PSS |
| --- | ---: |
| `openai` | 36,870 KiB |
| `anthropic` | 43,530 KiB |
| `httpx` | 16,813 KiB |
| `pal.llm.runtime` | 37,404 KiB |
| `pal.memory` | 43,978 KiB |
| `pal.runtime_app` | 63,333 KiB |

A separate cumulative run measured `pal.runtime_app` at 68,996 KiB, neither
provider SDK imported at that point; importing `openai` then `anthropic` added
11,492 and 16,485 KiB respectively. Importing the native extension at the end
added 1,158 KiB. `jieba.initialize()` in another already-imported jieba process
added 55,868 KiB; production `compose_runtime` calls `warmup_jieba()` at startup.
These import/initialization measurements establish plausible opportunities,
not exact attribution of the fully composed 172 MiB resident or additive
guaranteed savings. Removing the scheduler alone cannot remove the resident
interpreter, provider stacks or initialized dictionary.

## Installed native resident and production smoke

The actual bootstrap now supports `NativeCoreHost` in place of `PalCore`.
FF/libuv owns the ordinary/background turn, source/dispatch, deadline and
control lanes; the Python owner uses the existing business ports. Native reset
reserves quiescence and joins the prior turn before Memory mutation. `/btw`
uses a distinct temporary slot and transient resident, and cannot mutate the
main L1 conversation. `Generate` may emit provisional presentation deltas,
but native `Accept` and `Reply` control canonical L1 and output acceptance;
the terminal stream receipt is distinct from an ordinary reply ID.

An explicit CMake-built CPython wheel has been built for CPython 3.13 on Linux
AArch64 and installed into a separate virtual environment. The default CLI
selects the versioned native extension there; `--python-core` selects the
legacy resident. The existing sidecar managers still start as separate RPC
services and were not changed. A private `pal run --native-core`/`pal client`
smoke returned the offline stub response, stopped normally and yielded a
readable encrypted checkpoint. The actual bootstrap tests also exercised
`CORE_CONTROL`, background package completion, reset and `/btw`.
The installed candidate was additionally restarted across Python -> native ->
Python in the same private runtime directory using the existing `pal client`;
all three processes exited normally and the final encrypted checkpoint retained
all three settled turns, in order (`live/check_roundtrip.py`).

### Initial local performance measurement

`live/benchmark_runtime.py` ran separately launched resident processes from
the installed native candidate wheel, Python rollback first and native default
second, with the same offline stub configuration. A warmup and five consecutive
requests were sent via the existing Unix socket. Both processes exited normally
and each held six settled L1 turns. A subsequent comparison of the role,
semantic kind and parts of the messages found matching content across the two
checkpoints. These are single-run resident-only observations on the local host;
sidecar and client CPU/PSS are not included.

| Metric | Python | Native |
| --- | ---: | ---: |
| Median socket response latency | 261.86 ms | 297.60 ms |
| Resident CPU during five requests and final settle | 1.33 s | 1.44 s |
| Warm idle PSS | 176,157 KiB | 175,147 KiB |
| Sampled peak PSS | 176,634 KiB | 176,419 KiB |

The initial candidate has not demonstrated a local speedup or meaningful
whole-process memory reduction. Most business modules and dependencies remain
in Python; crossing and persistence costs remain in the measured path. The
isolated strict comparison corpus remains a separate test and has not achieved
full evidence equality. No measurement or smoke test authorizes switching a
live runtime; deployment remains a separate action.

### Final integrated candidate

The native branch reconciled the main branch's committed business changes
through `27874658` (including the newer cached-reasoning/prompt semantics)
without modifying that checkout or its uncommitted Bunshin work. The resulting
native package source is `f86d5d50`. Its Linux CPython 3.13 AArch64 wheel was
installed into an independent interpreter; installed module paths and contract
version were verified. Plain `pal run` selected native there. The same-root
Python -> native -> Python check passed again on this wheel, preserving three
settled turns. Both the initial and integrated candidate use the existing
sidecar RPC processes; the only resident-facing Bunshin change is bounded
capacity forwarding through the existing `BunshinEventPort`.

Final selected validation:

* Native/architecture, prompt, Btw, cache and compaction regression selection:
  240 passed, 7 skipped, 13 subtests passed. Additional focused lock/view
  regressions: 2 passed.
* Legacy module registration, channel, control, package, typing, checkpoint
  and CLI selection: 362 passed, 2 subtests passed.
* Python boundary edge contract: C++ port checks passed, 19 Python checks passed.
* Resident kernel verifier: warning-clean behavioral build, UBSan and TSan
  corpora passed, including concurrent duplicate ingress and joined teardown.
  ASan was unavailable because this host could not allocate its shadow region.
* Selected mypy contracts: 83 files passed. Formal model inventory and all
  generated implementation relations checked successfully; this is not a
  full TLC verification run.
* Final standalone strict differential/measure matrix: 13 scenario/wire
  executions, 13 valid native/reference evidence pairs, 0 MATCH, 13 DIFFERENCE,
  no timeouts or omitted cases. The report includes differences in causality,
  resident records, history snapshots, provider payloads and output/closure
  observations. The comparator continues to compare exact evidence; the
  implemented native resident is not proof of complete production behavioral
  equality. The run artifacts are under `/tmp/pal-native-merged-wire.q3acdoox`.

The benchmark was repeated on the integrated installed wheel after the other
test jobs had completed, again with one warmup and five messages per backend.
The checkpoint comparison asserted all six settled turns' roles, semantic
kinds and IR parts were equal on both paths.

| Metric | Python | Native |
| --- | ---: | ---: |
| Median socket response latency | 259.41 ms | 276.39 ms |
| Resident CPU during five requests and final settle | 1.31 s | 1.43 s |
| Warm idle PSS | 176,759 KiB | 176,123 KiB |
| Sampled peak PSS | 177,111 KiB | 177,219 KiB |

This second measurement also provides no evidence of a speedup or material
whole-process PSS reduction. The result is synchronous-reply latency measured
over the real socket; it includes the existing business pipeline and does not
isolate FF scheduler micro-latency. Private benchmark roots are under
`/tmp/pal-native-benchmark.8vf7cn30`.

## Native exclusive control transactions

The typed `control_work.hpp` claim/release contract adds a separate exact
exclusive lease for idle business effects, context changes and memory
maintenance. Admission uses the native phase, close residue, raw/normalized
user priority, source discovery and the exact calling owner-work attempt.
A named barrier cannot release an exclusive lease. Matching release has its
own capacity and remains available during shutdown; a lost issued claim
receipt fences successors. A vanished business owner is diagnosed instead of
leaving the native loop waiting indefinitely. Admission revisions retain
meaningful state changes across coalesced descriptor wakeups.

`NativeControlAdmission` retains the exact claim/release receipts and
withdraws a claim that completed after its Python caller was cancelled.
`NativeControlTransactions` runs existing manual Memory compaction and
configuration commit guards behind those native leases, with exact maintenance
tokens and a joined release. Domain deadlines remain validity checks, not a
Python admission scheduler; expiration does not clear an in-flight native
hold. The six actual Portal control tests passed, including a real manual L1
installation and stale/cancelled holder protection. Contract mypy passed 81
files. These transactions still need to be mounted by the complete native
production host; they are not an activation of the existing Pal process.

## Joined owner work and native automatic compaction

The live extension now enables one separately joined FF work lane for actual
source scans, dispatch of exact raw/derived references and timer invocations.
Its reserved batches are bounded independently from the turn effect lane.
Raw users count before channel compilation; refused-full users keep the same
prepared input while controls and timers behind them remain eligible. The
optional typed ordinary-source declaration disambiguates incomplete ordinary
scans from unscanned users (including the actual PackageCompletionSource with
a single capacity slot). Source faults preserve previously drained envelopes.
Native stop returns unissued references and waits for an active owner handler;
no callback runs on the FF thread. The original timer-only adapter remains
available for isolated compatibility tests, not production scheduling.

`Compact` is now a typed resident effect. Both preflight and generation can
return input/output budget advice; a provider attempt without an accepted draft
still consumes its round ordinal. Native enforces the three-install limit per
logical turn and folds waiting chat input into a fresh compacted context before
budget recomputation. The owner invokes the existing production
`MemoryCompactEffect`, including round closure checks, atomic L1 installation,
projection rebase and history hooks; the owner provides the existing failure
reply, rather than manufacturing a summary or another history. Stop after a
sealed tool batch now withdraws the next unaccepted generation instead of
inheriting the preceding batch's publication authority. The isolated fixture
port explicitly declares that it does not support real compaction.
The actual Portal tests included a real source-to-two-round production turn,
a real automatic compact installation using fixture budget advice and offline
provider frames, the three-install boundary and a provider-attempt ordinal,
plus exact post-seal interruption. The 65-test focused regression passed;
contract mypy (79 files), generated formal inventory and independent C++
developer/phase tests passed. The C++ edge contract passed; its Python
verifier initially resolved a different editable-created Pal checkout, then
53 pinned-worktree Python tests and 7 subtests passed. The script now uses an
explicit interpreter and the current checkout ahead of other editable packages.
The strict 13-scenario differential rerun produced 13 validated DIFFERENCE
artifacts, zero matches/timeouts/skips (`/tmp/pal-native-compact-wire.l3x16qoj`).
No native performance claim follows from these results.

## Native deadline ownership and event-transfer contracts

One-shot deadlines now live on the resident's own FF/libuv loop (one native
timer handle, no Python deadline heap). Deadline identities reserve an
independent bounded slot; cancellation coalesces a native wake independently
of ordinary user ingress. Exactly one typed due/cancelled/shutdown/unavailable
receipt settles every transferred deadline, including schedule-vs-stop races.
The live owner mailbox holds that receipt's capacity until the callback is
started or withdrawn, so an awaiting business callback cannot cause an
unbounded queue of later due callbacks. `NativeTimerScheduler` implements
the original module scope/handle contract using owner-local callbacks and
exact incarnation guards; stop cancels pending deadlines and joins already
started callbacks. `ControlRequests` now uses the timer and delivery contracts
without a dependency on `PalCore` or its main loop.

The built-in event sources now support optional bounded transfer capacity;
the original plugin source API remains accepted. In particular the resident
Bunshin event adapter passes capacity to the existing RPC client before
draining, not by truncating a transferred result. No sidecar implementation or
process boundary was changed. The typed `OwnerWorkPort` contract and tested
`NativeEventOwner` business adapter are prepared for native scan/dispatch:
original envelopes survive bounded transfers, a refused-full user keeps its
prepared input and exact reference, legacy/derived overflow is not lost, and
failed scans retain already drained events. The subsequent stage below connects
the actual FF source-work lane.

The actual Portal extension's two CTest groups passed (ten live bridge tests
and six native timer tests). The independent resident verifier passed its
warning-clean behavioral, UBSan and TSan corpora including concurrent timer
cancellation/stop, and consumer/rejected-use probes. AddressSanitizer could
not initialize its shadow allocator on this host. The focused 96-test live,
timer and production/architecture regression selection passed, as did the
95-test source/registration/legacy-timer selection (two subtests) and final
14-test native timer/event-owner/bounded-source selection. Contract mypy passed
79 files and the generated formal inventory passed. These results do not
assert that the production default resident has been replaced.

The existing 13-scenario differential entrypoints all completed after the
deadline-owner change, with both evidence artifacts validated: **0 MATCH,
13 DIFFERENCE, 0 timeouts or skips** (`/tmp/pal-native-timer-wire.bvl4g3i0`).
The comparator remains strict.

## Event-driven production effect transport stage

The opt-in `_pal_native_resident` Portal module was built and imported against
the pinned FF/Jacquard kernel and actual Pal Python interpreter. `LiveSession`
uses a bounded typed mailbox and a coalesced descriptor wakeup; no C++ worker
calls Python or holds the GIL while waiting for business effects. Every exposed
effect attempt has a distinct identity, including a known pending-close retry
of the same resident ticket. Native stop now separates quiescence from join,
keeping the service owner able to settle effects until the loop exits.

`NativeResidentBridge` connects the descriptor to the existing owner asyncio
loop and carries joined background receipts. `NativeRoundEffects` calls the
production `AgentTurnRuntime` and `TurnExecutor`, not `PalCore`, `TurnManager`
or a Python turn program. The original channel event and immutable binding
stay owner-local; the native reducer chooses admission, interjection prefix,
generation, acceptance, tool ordering and close. The interjection projection is
shared with the Python reference. Both Portal transports use the same effect
wire codec.

The opt-in CTest bridge case passed all ten tests (real extension, owner-loop
asynchrony, background refusal/stop/close, accepted batch stop, exact close
retry attempts, bounded source receipts, owner destruction, real two-round
production chat/background/interjection over offline I/O, and actual package
source joined teardown via the native observation port). The broader focused
regression run passed 127 tests and 7 subtests; the additional interjection and
source cases and the final CTest run also passed. The warning-clean independent
resident verifier and developer/phase corpora passed. Its refused-invoke setup
previously armed the rejection after releasing the asynchronous Accept receipt;
the test now arms before release and settles an unexpected taken request before
quiescing, without changing the behavioral assertions. Contract mypy passed 77
files, and the formal inventory passed. The new transport has not yet received
its own full sanitizer matrix; the preceding stage's results do not cover it.

The full existing differential corpus again completed with both artifacts
validated in all 13 cases: **0 MATCH, 13 DIFFERENCE, 0 timeouts or skips**
(`/tmp/pal-native-live-wire.w37ksl2a`). No comparator relaxation. The live
transport tests demonstrate a real asynchronous effect composition, not a
complete production runtime entrypoint, and establish no speed or PSS claim.
The remaining timer, source dispatch, control, compaction and module-lifecycle
authorities must move to the native resident before replacing `pal run`.

## Native background admission stage

The resident now accepts a typed `BackgroundOffer` on the FF owner loop. Its
admission decision uses the same Jacquard lease and generation as chat, including
already-posted user input, barriers and retained close obligations. A transferred
offer is refused on shutdown rather than silently dropped. Once admitted it owns
the same effect schedule and close, with a joined terminal receipt; a background
turn cannot fold queued chat input. The FF event and effect receipt paths now
queue even owner-local submissions rather than reentering a reducer inline.

`OpenBackground` transfers only a single-use reference into the production Python
effect owner. The background observation builder is shared with the actual package
completion source; the internal L1 message, initiating correlation and opening
delivery binding are retained without a synthetic chat input or Python turn
program. A proved unbound reference rolls back the native reservation without
asking Memory to close an unopened L1 turn. The production source also uses the new
host-independent `CORE_CONTROL.offer_background_observation` contract, rather than
building a Python continuation itself. Admission refusal permits retry; cancellation
requests stop separately from the joined completion. The existing Python host
implements the contract, and the effect registry accepts the same observation
value. The native bridge from that control port is not yet connected in a deployed
runtime.

The C++ developer tests and generated phase-relation corpus passed. The Python
production/package/edge/reference selection passed 87 tests (7 subtests), including
two real production rounds over the package completion observation, stale reference
rejection, immutable reply routing, and the old package cancellation behavior.
The subsequent control-port refactor passed the full 110-test focused regression
selection (7 subtests), plus the separately added chat-input rejection test.
The warning-clean
resident verifier, UBSan and TSan verifiers, compile probes and the independent
edge port verifier passed; ASan could not initialize its allocator on this host.
Contract types (75 files) and formal inventory passed. The 13-scenario rerun with
native background scheduling produced validated native and reference artifacts in
all cases: **0 MATCH, 13 DIFFERENCE, 0 timeouts or skips**
(`/tmp/pal-native-background.v4n8gofg`). The strict comparator was unchanged.
The final edge rebuild was also checked with ordinary and priority/barrier
entrypoints; both artifacts validated, with the existing differential mismatches
still present (`/tmp/pal-native-background-final.zujod3ii`).

## Shared production effects stage

The native Python edge no longer builds a miniature LLM request or invokes the
codec directly. `ExternalTurnContext` has no Python turn program;
`NativeRoundHost` composes the production agent kernel, LLM endpoint, Execution
registry and resident history owner. `TurnExecutor` now shares the prepared
generation/accept/abandon operations and an explicit tool batch seal between
its existing Python host and the native scheduler. Deferred generation does
not publish assistant/tool authority before Accept. Native Invoke uses real
Execution dispatch and canonical result commit, not a synthetic L1 tool result.
The restore path uses the production snapshot coordinator and interruption
normalization without importing the Python application startup.

In both ordinary wire scenarios, after connecting Invoke, each of the two
actual encoded request bodies differed from the Python reference **only** in
the private history-directory path inside the system prompt. This was a
separate diagnostic comparison of the captured bodies; no normalization was
added to the actual comparator, and ordered tool schemas were exactly equal.
The provider observation, history and resident causal lanes still differ;
in particular the experiment records separate private roots, distinct opaque
runtime IDs and different observation coverage. This is not a MATCH claim.

The staged effect rerun reached all 13 real entrypoints with both evidence
artifacts validated: **0 MATCH, 13 DIFFERENCE, 0 timeouts or skips**
(`/tmp/pal-native-effects.USX3pn`). After the restore coordinator change, the
restart entrypoint again produced a valid differential artifact
(`/tmp/pal-native-restore.WEwTEw`). The focused production/edge/reference
regression selection passed 160 tests, the architecture/port/ownership selection
passed 21 tests, the contract type check passed (75 source files), and the
formal-model inventory check passed. The strict sink requires further work;
no deployment was attempted.

See [MIGRATION.md](MIGRATION.md) for the full resident cutover scope and the
RPC-only sidecar boundary. The current stage does not yet replace the
production resident entrypoint or complete non-chat resident behavior.

## Independent history-boundary follow-up

The native edge previously emitted `restore` even when no snapshot existed and
omitted the history `close` boundary. It now records restore only after the
production memory owner installs recovered state, and records close after
confirmed RAM settlement independently of checkpoint success. Pending or
unconfirmed settlement is still reported through the closure receipt, not as a
successful history close. Both ordinary wires now capture native history in the
order `admission`, `round`, `round`, `close`, ending with a settled L1 turn.

Independent reruns with the existing pinned application build: all 13 entrypoints
completed within the 115-second per-process bound, and both evidence artifacts
passed validation in every case. **0 MATCH, 13 DIFFERENCE, 0 timeouts or skips.**
The edge Python developer/verifier selection passed 50 tests; the developer
selection passed 32 after the final protocol annotation update. The seven demo
CTest cases and illegal CLI probe passed. TLC checked the generated
`ResidentPhase.tla` (5 distinct reachable states, no invariant violations);
this covers only the phase relation, not effect execution or I/O.

The comparison remains strict. In particular, the two paths still use different
request assembly, history serialization and resident observation coverage. The
long-history runs again measured only combined process-tree PSS, with no usable
idle sample or isolated Portal-crossing cost; they establish no speedup or
memory saving. Local rerun artifacts: `/tmp/pal-native-boundaries.5zVQpQ`.

## Repair pass

All 13 real entrypoints ran with a 115-second per-process bound. Both v1
artifacts passed reader validation in every run; **0 MATCH, 13 DIFFERENCE,
0 timeouts or skips**. The strict pytest matrix run before the journal fix
also reported 13 differences; its separate illegal-CLI probe passed.

- A `FaultStep` arms the endpoint fault but does not acquire a gate hold. A
  rendezvous still holds until explicitly released. Outbox rejection is armed
  before local acceptance; it produces neither a receipt nor remote delivery.
  The outbox observation uses the opening binding and actual reply text, not a
  text handle. Remote failure after acceptance still has its own delivery record.
- Restart now seals and releases evidence ownership at the saved round, kills
  and reaps both first writers, then opens successors on their own private roots.
  Native restore reads the encrypted journal **including its deltas**; reading
  only its base checkpoint lost the accepted tool pairs. The successors preserve
  both original ordered call/result pairs in interrupted L1 and produce no new
  provider, tool, outbox or delivery records. This checks restart/no-replay for
  this fixture, not equality of the two artifacts.
- Interjection is captured at the next legal history boundary instead of as an
  invalid v1 boundary. The provider writer adds the JSON tag exactly once. The
  differential pairs records by full ID, drains both artifacts for real lane
  totals, and reserves diagnostics for each lane. Missing IDs, unequal causal
  links and unequal payload bytes all still fail the comparison.

Ordinary requests still differ in system prompt, endpoint/model and generation
policy, native replay/prefix and cache-routing evidence. The reference does not
capture every native resident observation and the history serializers differ.
Removing a JSON tag or making the report more precise does not fix these gaps.
The next ordinary-run change should reuse the production request assembly and
projection against one fixture endpoint, then capture the actual comparable
fields on both sides. Do not synthesize absent resident events for the oracle.

The two long-history runs still give raw observations only, not a performance
comparison. The OpenAI run sampled 202053632 bytes peak whole-tree PSS and
13331730924 ns native-path wall time; Anthropic sampled 200930304 bytes and
15054726108 ns. Neither reached the idle window, and the Portal crossing is not
isolated by this driver.

## Slice A/B/C integration run (before repairs)

The opt-in executable now builds and links against libuv and CPython 3.13. The
run used clean Flux Foundry and Jacquard snapshots at the declared pins, Portal
at the declared base plus the local ownership/conversion extension, and the Pal
source at the reference pin. No production runtime was opened. The illegal CLI
input probe passed. Resident developer and verifier corpora passed, including
UBSan/TSan; ASan was unavailable on this host. Jacquard's generation check found
no drift; TLC was not run. Portal's Python backend and exception tests passed.

All 13 sink entrypoints were attempted: **0 MATCH**, 10 reported `DIFFERENCE`,
and 3 timed out at a 145-second per-process bound. The comparator and fixture
bytes were not relaxed. The principal findings were:

- On each ordinary wire both sides produced complete, readable artifacts with
  two provider, four tool, one outbox, one delivery and one closure record.
  Native recorded 41 resident observations and four history records; the
  reference recorded 14 and two respectively. Their causal links and provider
  request/prefix/route evidence were unequal. Native also wrapped its JSON body
  twice before capture; unwrapping alone would still leave different system
  messages, model configuration and routing inputs.
- `priority_and_barriers` did not finalize the native evidence artifact.
  `stale_teardown`, both interrupt cases and `remote_failure` returned differences
  rather than a match. `revoked_tool`, `outbox_rejection` and `transport_loss`
  timed out: the native callback holds a fault schedule occurrence the driver
  does not release. These are experiment integration failures, not skips.
- Both restart writers published the matching durable-cut marker. The reference
  handled termination by exiting zero (the driver expected a signal exit), and
  the native successor rejected the nonempty evidence directory. Restart
  recovery and no-replay are **not** established end to end.

Both `measure long_history` runs collected peak PSS for the combined native and
reference process tree, sampled every 10 ms. They also collected native-path
wall and summed `post()` call times. Idle PSS was unavailable because the tree
did not reach the required 250 ms quiet window; Portal crossing cost was not
isolated. Both measurements ended in `DIFFERENCE`, so these are observations,
not a matched-workload performance comparison.

| Wire | Sampled peak tree PSS (bytes) | Native path wall (ns) | Sum of `post()` calls (ns) |
| --- | ---: | ---: | ---: |
| `openai_completion` | 202255360 | 10091741359 | 597075 |
| `anthropic_messages` | 200285184 | 11512551593 | 1159892 |

## What the driver does

`pal-native-demo <native|differential|measure> <script> <wire>`:

1. Rejects illegal input (arity, unknown names, mode/script mismatch, zero capacity)
   before any state is opened; exit code `2`.
2. Creates one fresh private experiment directory (roots, evidence, report) under the
   system temporary directory. No Pal installation, settings or service is consulted.
3. Resolves the immutable `FixtureCorpus` **once** via `select_fixture` and passes that
   same corpus unchanged to `PythonEdge::open` and to `reference_launch`.
4. Opens the native edge, then spawns the production Python reference adapter with
   `reference_launch` as a **separate** supervised process (its own process group, own
   mutable root, own evidence directory, no shell, no arguments from the script name).
5. Posts the corpus' indexed ingress envelopes as `UserInput` events and executes the
   script's driver program: fixture rendezvous (`wait_at`/`release`), injected control
   events from live leases (interrupts, named holds, duplicate task receipts) and, for
   `restart`, the supervised writer protocol. The two lease races run the shared ordered
   programs declared as `ScheduleRecord` in `contracts/pal_native_corpus.pyi`: named
   holds, indexed ingress, admission probes and the duplicate receipt are applied at
   their declared boundaries, reductions are observed through the local `Resident`, and
   the gate rendezvous is the package's declared occurrence.
6. Joins the `Resident`, releases every gate it took, then closes and joins the edge.
   A `restart` writer is stopped by termination at its durable point — never by a clean
   save — and is reaped before a successor opens the same private point.
7. After the writers joined, opens one `read_evidence` reader per origin with the
   selected corpus and compares the streams record by record: `EvidenceId`, sorted
   causal references and the exact payload bytes. Both streams must end together.
8. Writes `report/report.txt` and returns `Report`; exit code `0` only when every check
   passed and there is no difference, else `1` with a reason.

## Checks executed in this worktree

Environment: Debian, `g++ (Debian 14.2.0-19)`, `cmake 3.31.6`, `ninja`, Linux `/proc`
with readable `smaps_rollup`.

| Check | Command | Result |
| --- | --- | --- |
| All driver translation units compile warning-free (`-std=c++20 -Wall -Wextra -Wpedantic`) | `g++ ... -Iinclude -fsyntax-only demo/*.cpp` | pass, no diagnostics |
| Developer corpus configures, builds, runs | `cmake -S experiments/native_core -B <tmp> -G Ninja -DPAL_NATIVE_BUILD_APP=OFF` + `cmake --build` + `ctest` | 7/7 tests pass (0.34 s) |
| Driver composition: every module translation unit in a target, CLI symbols defined by composed sources | `PAL_VERIFIER_BUILD_DIR=<tmp> python -m pytest tests/isolated_demo/verifier -q` | 4 passed, 14 skipped (the sink cases need the pinned externals) |
| Repository harness entry point | `python -m pytest tests/isolated_demo/developer -q` | 1 passed |
| Application configuration fails visibly without the pinned sources | `cmake -S experiments/native_core -B <tmp> -G Ninja` | configure stops with `input blocker: PAL_NATIVE_FF_INCLUDE_DIR is empty ... af454029...`, naming the pin instead of substituting a fixture |

Developer corpus coverage (what is proven by test, not by reasoning):

- CLI parsing: accepted shapes, arity/unknown-name/mode-script rejections, enumerator
  spellings round-trip, fixed finite capacities.
- Evidence comparison: equal streams match and are tallied per lane; a payload byte
  difference is reported with its offset and record; causal-reference differences; a
  digest mismatch and a different fixture selection are differences, never matches; the
  same digest in other hex case still matches; an unpaired trailing record names the
  shorter stream; an unreadable artifact propagates instead of becoming an empty
  comparable stream.
- Report rendering: verdict, corpus digest, workload size, every check, every
  difference, named-unavailable observations, units, per-lane record counts, reproduction
  commands, out-of-scope list, determinism; atomic write leaves no partial file.
- Driver programs: corpus-driven scripts inject nothing; `stop_before_accept` interrupts
  an open stream and releases the same gate; `stop_after_accept` posts the interrupt
  twice and releases once; `restart` waits at `accepted_round_saved`, publishes its
  marker and waits to be terminated while the continuation writer adds no ingress;
  `priority_and_barriers` and `stale_teardown` reproduce, step for step with their
  declared order asserted, the shared programs in `pal_native_corpus.pyi`
  (`ScheduleRecord`): the two distinct named holds enabled from idle, the first envelope
  observed pending with no lease, background admission probed as `barrier` under both
  holds and under the shutdown hold alone, holds cleared one at a time, the queued chat
  taking its reservation, the interjection posted while the first tool is in flight,
  observed queued and folded at the safe point rather than admitted as a second lease,
  remaining ingress one opening per release; and for the stale race one envelope, the
  retained released lease, the sole successor, the declared `model_stream_open` hold,
  exactly one duplicate receipt for the retained lease, the ownership check on the
  successor, then the release and a normal finish.
- Supervision: exit codes and signal termination are preserved, an exec failure exits
  127 instead of looking like success, a bounded wait expires while a writer still runs,
  termination is a signal and the child is reaped, markers are matched by exact bytes.
- Reduction rendezvous: the recorded stale task receipt keeps the presented identity,
  the live lease awaited at rejection and the phase at rejection; a different reduction,
  an unrelated mark or a rejection without lease identities records nothing, the first
  identity for a lease is kept, and the record stays bounded and reports overflow.
  Because enqueue success is not reduction, every asserting step waits: a named hold is
  not asserted until the coherent view shows it applied or cleared (so the barrier probes
  observe the declared pair and then the shutdown hold alone), a lease is waited for
  before it is remembered or presented, and the stale receipt must be observed for the
  retained lease against the running successor before the ownership check and the gate
  release.
- Whole-tree memory: the owning tree is sampled with real PSS/RSS and no unreadable
  contributor, an invalid root is a diagnostic rather than zero usage, a quiet tree
  settles, and the monitor keeps a real peak sample.

## Initial isolated module delivery (historical gaps)

- The `pal-native-demo` executable was **not built or linked here**: the sibling module
  implementations (`resident_kernel`, `python_boundary`) and the pinned Flux
  Foundry/Jacquard/Portal local builds and the Pal Python environment are absent from
  this isolated worktree. That is an input blocker for the application target, not
  permission to substitute anything.
- Consequently no scenario was executed, no evidence artifact was produced and no wire
  comparison, timing or memory number exists yet for either wire shape. This report
  claims none.
- The per-script driver programs (which fixture rendezvous each script uses, which
  control events the driver injects, and the post-restore ingress slice) are validated
  at the plan level only, including the declared `ScheduleRecord` order for the two
  lease races. Whether each program agrees with the reference adapter's own scripted
  program can only be shown by an executed differential run.
- The restart marker protocol (`restart-ready.v1`, termination at the durable point, no
  overlapping writer, restore + full-point close) is implemented and unit-checked in its
  pieces; the end-to-end two-incarnation choreography is unexecuted.

## Measurement definitions (for when the application runs)

- `native_path_wall` (ns): first ingress post to a joined `Resident`, native path only.
- `native_dispatch_total` (ns): sum of every `Resident::post` call on the driver thread.
- `portal_crossing`: named unavailable — `PythonEdge` exposes no per-submit crossing
  counters, so loop, crossing and full-path latency are not separable from the driver.
- `idle_tree_pss` (bytes): whole isolated process tree (demo + Python child and its
  children) sampled once after the tree has been CPU-quiet for 250 ms, before ingress.
- `peak_tree_pss` (bytes): largest whole-tree sample during the run, sampled every 10 ms.
- `reference_path_wall` is not reported; the reference adapter's exit status and its own
  evidence are the comparable facts.
- Any unreadable PSS counter is counted and named as an unavailable observation; a
  missing counter never becomes zero usage, and no percentage saving is derived.

## Out of scope

Production host/entrypoint cutover, manual compact, reset, `/btw`, model switch, full maintenance/control,
PluginHost/discovery, proactive work and Bunshin workloads remain on the Python path.
No live settings, credential, service, channel, production runtime root, deployment,
activation or push is touched. Jacquard generated-spec checks are structural, not I/O
proof.

## Requirements for acceptance

1. Keep using the pinned offline build inputs and the real Portal session.
2. Align production request inputs and capture actual comparable observations on
   both paths; do not suppress meaningful provider or resident differences.
3. Rerun the full sink corpus after any parity fix. Report only matching
   evidence as `MATCH` and distinguish raw observations from comparative
   performance claims.

## Native HTTP continuation (phase 1 development slice)

A private C++ libcurl/OpenSSL multi-socket port now runs in the actual native
Resident loop through an optional LoopService. FF's pooled NextAwaitable
delivers one observation per completion. The Portal compatibility worker can
consume binary HTTP/SSE while releasing the GIL and using the existing
FdLease cancellation contract. An explicit opt-in native endpoint factory
uses the upper bound codecs and existing model rules. The native HTTP path
does not link Codex or Rust/Tokio. No default backend switch or online
activation has been made.

The baseline evidence audit found that the reference fixture inferred closure
extent from the turn's exit label, rather than the observed memory close.
The reference producer now reads actual settlement state. The production
native Invoke adapter previously pre-rejected withdrawn aliases as effect
faults instead of passing the accepted batch member through Execution's
ordinary paired-result path; that duplicate check has been removed and
covered by regression. The final reference adapter also joins the actual
interrupt/close acknowledgement before reporting its state. An accepted tool batch retains the authority to
record all paired results, then stops if the result contains uncertain
confirmation advice. A known output rejection after L1 accepts an answer is
now a typed `DeliveryRejected`, not a fictitious delivery receipt or a claim
that the accepted answer disappeared. Unknown external acceptance remains an
uncertain fault. These receipt additions require live contract version 2.
No comparator normalization has been added.

### Observed validation (Linux AArch64, 2026-12-01)

The full private corpus matrix produced 13/13 observable `MATCH`:

- ordinary (both OpenAI completion and Anthropic messages)
- priority/barriers, stale teardown, stop before and after accept, restart
- revoked tool, outbox rejection, remote failure, transport loss
- long history (both wire shapes)

Each strict evidence comparison still returned `DIFFERENCE`. The unchanged
observable projection compares L1 message content/state at admission, close
and restore, provider requests, tool calls/results, reply acceptance/content,
delivery receipts and closure outcomes. It does not cover routing identity,
archive metadata, live stream presentation/timing or internal traces. The
reference's stop-before-accept case was also re-run with its minimal close
acknowledgement fix. Reproduce via `demo/check_observable.py --demo <built-demo>
--output <private-artifact-directory>`.

The selected native resident/LLM/runtime/architecture regression set passed
154 tests and three subtests; the provider/auth/compaction regression set
passed 248 tests. Final native HTTP/codec/runtime focused regression passed
33 tests (31 port/codec cases and two installed runtime/OAuth cases).
Counts overlap. The contract mypy check passed all 86 source files;
formal inventory and generated implementation relations passed (not a full
TLC run). The HTTP tests include real loopback binary, duplicate headers,
incremental SSE, bounded response/backpressure, cancellation, timeout,
connection reuse, HTTPS rejection/verification, FF awaitable/Resident
integration, worker retirement, repeated invalid admission followed by reuse, all four
ordinary wire shapes and a real private NativeCoreHost reply/checkpoint. There are no live-provider credentials
or calls in these tests.

The platform-specific CPython 3.13 AArch64 wheel was built, installed in a
separate virtual environment, imported from outside the checkout (contract
version 2 and HTTP enabled) and verified against the final source. The local
HTTP runtime/OAuth tests passed there (2 tests). The installed-wheel private
stub roundtrip restored all three settled turns across Python -> native ->
Python, with joined host shutdowns and no legacy export/migration needed for
the existing journal format. The separately built HTTP-disabled ABI-v2 live
module also passed the 18 existing native bridge/host cases. An initial
overlong temporary Unix socket path
was corrected by repeating the check with a short private temporary root.

UBSan with halt-on-error passed all nine generic HTTP/TLS driver cases.
TSan with halt-on-error passed the three cross-thread bridge worker cases
(normal, cancel and pre-admission cancel) using the actual Resident loop.
GCC warns that FF's `atomic_thread_fence` operations are not modeled by TSan;
this is a focused check, not a proof of all race freedom. GCC's ASan cannot
initialize its address-space allocator on this host, even for an empty test
program; no ASan coverage is claimed.

### Transport-only measurement

`transport/benchmark_http.py` compared three independent SDK/native process
pairs, each with ten measured requests after one warm-up, same loopback HTTP
server, 80,000-character user input and identical parsed request JSON. The
native child includes the existing FF Resident and transitional Portal bridge.
The server and other host processes are excluded from the process PSS and CPU.
Median of each process's recorded metric:

| Metric | SDK | Native HTTP |
| --- | ---: | ---: |
| Warm PSS (KiB) | 68,504 | 47,631 |
| Baseline PSS (KiB) | 42,120 | 42,124 |
| p50 (ms) | 52.59 | 54.07 |
| p95 (ms) | 57.09 | 59.57 |
| Process CPU per ten requests (s) | 0.0938 | 0.1008 |

The measured warm transport-process PSS is lower by 20,873 KiB (30.5%).
The native observations did not load either provider SDK. This does not
establish a whole-Pal saving, a latency improvement, or a CPU improvement;
those are separate gates. The host is memory-constrained, and the temporary
JSON/hex compatibility crossing is not the final native data path. The
WebSocket and unimplemented data-plane phases remain explicit work, not
implicitly enabled by this result.


## Native WebSocket continuation (Linux AArch64, 2026-12-01)

The same optional libcurl/OpenSSL target now includes a generic persistent
WebSocket connection service. Upgrade, send, receive, probe and joined local
close execute on the existing Resident/libuv loop. FF's pooled typed
awaitable resolves one operation. The Portal worker compatibility layer
releases the GIL; upper Responses code retains credential/model isolation,
continuation, terminal markers and submission receipts. Legacy websocket
imports are lazy. Authorized Responses HTTP input counting uses the native
HTTP port when selected, without SDK replay. No sidecar contract changed.
The separate `PAL_NATIVE_WS_PILOT=1` switch is opt-in; upgrade status/headers
are retained, but libcurl may not expose complete refusal bodies. A missing
body is not synthesized into a provider-specific quota or auth code. Live
provider/activation parity remains a gate.

Regression evidence: 93 selected native/legacy HTTP, WebSocket, endpoint
composition and private runtime tests passed (before final staged-cancel,
idle-close and auxiliary-count additions). The final WebSocket port suite
passed 18 cases, including fragmented UTF-8/binary, 2 MiB message exchange,
ping/pong, WSS certificate validation, failure/timeout, staged and in-flight
cancellation, idle peer close, continuation/credential rotation, and actual
Resident worker shutdown. The four worker cases used TSan (with the same
FF atomic-fence instrumentation limitation as before). Seven generic driver
cases passed under UBSan. The auxiliary count/endpoint suite passed 21
cases. Contract mypy passed all 87 sources. The rebuilt ABI-v2 native wheel
with both `HTTP_ENABLED` and `WS_ENABLED` was installed privately and passed
three runtime HTTP/OAuth/WS cases from outside the checkout. No live provider
requests.

The isolated benchmark uses identical parsed request JSON (80,000 characters,
3 independent process pairs, 10 measured requests after warmup, one physical
socket per process). Median of each run's measurements, with the same native
Resident instantiated in both modes (`benchmark_ws.py --resident-baseline`):

| Metric | Python WS | Native WS compatibility |
| --- | ---: | ---: |
| Warm PSS (KiB) | 43,125 | 44,207 |
| p50 (ms) | 4.42 | 12.68 |
| p95 (ms) | 5.43 | 18.90 |
| CPU per ten requests (s) | 0.0346 | 0.1207 |

The native path did not import `websockets` or `openai`; nevertheless the
current JSON/hex Portal bridge costs more than the small Python WS library.
Without a Resident in the legacy child, its warm PSS was 39,904 KiB versus
44,235 KiB native. This is a measured regression for the compatibility
slice, not an end-to-end speedup claim. The common typed model-service `.def`
and native data path are the next step, without an unnecessary wire roundtrip.

## Typed IR and common external model service (first native slice)

Native Message/Tool/Request/Response values use closed semantic variants and
explicit ordered JSON extension fields. Canonical Python serde roundtrips
cover every message part, tool-result/snapshot truth, replay envelopes,
scoped instructions, generation policy and usage. Unknown semantic fields,
invalid role/scope/artifact authority, duplicate keys and out-of-range
integer conversion are rejected. `Ref<T>` construction is sealed by the
common native library; an IR value does not retain a converter-local shared
pointer deleter. Heap reservation is bounded and message-count-based.

A single `model_service.def` is expanded into the Portal async contract and
native module ABI. Two separate basic-text native converter images use the
same generic HTTP owner and FF/Portal invocation adapter. The host wraps the
single Portal-erased invocation in a lightweight generation guard, without
a second Portal operation state or JSON method dispatch. The isolated test
executes actual loopback provider calls, publishes a different shape while a
pull is outstanding, refuses old prepared/new admissions, and allows old
stream settlement. It checks `RTLD_NOLOAD` after retirement and holds the
old ResponseRef across actual image unload. Parsed provider request JSON is
compared against the existing Python codecs. Unsupported operations and
nontrivial semantic inputs are explicit refusals; no weaker wire request or
SDK fallback is emitted. The production NativeCoreHost does not yet mount
this model service, and the modules do not claim streaming, tool/replay or
model-policy parity. Eight isolated IR/model service tests passed in the
final Release build and the UBSan build (halt-on-error). The latter also
checks the actual dynamic unload and post-unload native value lifetime.

`ir/benchmark_ir.py` measured 12,000 ordinary messages/parts containing
9,384,890 UTF-8 text bytes, with nested metadata and a 12,392,671-byte
canonical JSON input, in three independent Python/native process pairs.
Both release their input/temporary JSON structures before PSS measurement;
retained allocator pages are included. The messages/parts/text byte counts
match. Median results on the AArch64 host:

| Metric | Python IR | Native IR |
| --- | ---: | ---: |
| Baseline PSS (KiB) | 18,562 | 601 |
| Held PSS (KiB) | 58,608 | 31,755 |
| PSS above baseline (KiB) | 40,046 | 31,154 |
| Materialization CPU (s) | 1.178 | 0.595 |
| Materialization wall (s) | 1.175 | 0.591 |

The incremental PSS is 22.2% lower and materialization CPU approximately
49.5% lower on this isolated text/metadata workload. This is neither a
whole-Pal PSS forecast nor a full native shape latency comparison. The
current production history remains Python-owned; native L/R, complete
converter parity, Execution and encrypted mapped persistence are still
separate gates.

### Final compatibility boundary and regression gate

The architecture inventory identified unreviewed dynamic capability/close/SDK
exception probing in the compatibility paths. Those are now explicit
contracts (`NativeFeatures`, owning `HttpExchange`, concrete lazy SDK error
adapters). No dynamic-access baseline was widened. Native provider error
classification still does not load the SDKs solely to classify a failure.
The final selected Python IR, L1/history, native host HTTP/WS, authentication,
endpoint and architecture regression suite passed 234 tests and 83 subtests.
Contract mypy passed 89 files, and formal inventory/generated relation checks
passed. This is not a full TLC run or a claim that every project test batch
was executed.
The final transport wheel was rebuilt after the Python contract cleanup,
verified to contain the final Python sources, and installed in the private
interpreter. ABI v2 and both HTTP/WS capability flags were checked outside
the checkout; all three private installed-runtime HTTP/OAuth/WS tests passed.
The typed model modules remain a separate CMake candidate, not an implicitly
activated wheel feature. The live Pal checkout and runtime root were untouched.

### Typed streaming text and joined model observations

The same two shape images now decode ordinary streaming text with
request-local codec state. Semantic terminal markers are staged until the
generic lower transport joins; the module never mistakes a marker for a
released HTTP request. Explicit cancellation can discard a staged result.
Native replay is checked for matching lineage and semantic text before
reuse. The provider-specific event and usage logic remains inside the
external shape images. No production model-service selection has changed.

The first Release gate passed 23 isolated model/IR tests, including
fragmented multibyte SSE, partial usage, committed blocks, same-lineage
replay, JSON fallback, errors, truncated streams, cancellation both before
and after the semantic marker, and module replacement during an outstanding
pull. Tests use loopback only. Unsupported provider capabilities remain
explicit, and production model-policy parity is still a separate gate.

### Immutable native upload cursor and final gate

The native HTTP port now accepts a fixed-length sequence of resident-sealed
immutable byte references as an alternative to the contiguous request body.
The forward-only transfer cursor consumes at most the libcurl read buffer
capacity and releases each transfer-local prefix reference independently of
the history owner's pins. Cancellation detaches the easy handle and drops
the unused suffix; consumed bytes do not prove provider acceptance. Rewind
after consumption is refused. The generic port does not learn L/R or model
semantics. Existing encoders still use their contiguous-body path; native
history and projection must adopt this source before claiming savings.

The final Release run passed 36 isolated native model/IR/HTTP tests. The
final rebuilt UBSan run (halt-on-error) passed 43, including seven WebSocket
port regressions. In particular the upload tests exercised exact binary
content over HTTP and verified HTTPS, repeated references on a reused
connection, empty bodies, validation before admission, and cancellation
after the receiver obtained a prefix of a stalled large upload. Model
module ABI 3 accounts for the new Request layout. The selected Python
semantic/history/architecture suite passed 222 tests and 66 subtests;
contract mypy passed 89 files, and formal inventory checks passed.
The isolated Release and sanitized runs skipped 14 and 25 compatibility
bridge/live fixtures respectively because those integration binaries were
not selected for this tranche. Full project batches, full TLC and a fresh
private wheel/live integration build were not run for this tranche. No
external provider calls, sidecar changes, live endpoint selection or
runtime activation occurred.

### Four native shape images and typed input counting

OpenAI Responses and Gemini Interactions join Completion and Anthropic
Messages as separately loadable ordinary-text JSON/SSE converters on the
same Portal model-service contract. The item/step state machines validate
commit identities, order, closure and the final authoritative list before
settling; a malformed or inconsistent terminal cannot rewrite an earlier
observed item into a successful native response. The converters
preserve exact same-lineage text replay, merge partial usage evidence, and
distinguish provider failure from malformed successful HTTP envelopes.
Gemini's empty token-limited response preserves a length receipt without
inventing text. The request and normalized final response evidence are
compared against the existing Python codecs on identical offline frames;
terminal-only frames yield a sealed result rather than synthetic previews.

The three existing provider-counting shapes now implement the common
Count operation for supported text requests. Shape-specific JSON is built
from the same payload projection without a dump/parse roundtrip. A trusted
binding explicitly enables counting via the count_input option, which
is validated and compiled to a typed policy once when the image binds;
invalid options refuse publication. The typed one-shot JSON collector
uses the same borrowed HTTP port and joins physical completion before
delivering a Counted receipt. Unprojectable Gemini steps are refused
instead of silently reducing the counted input. Retirement, admission
capacity, errors and timeouts are exercised on the actual FF owner loop.
Completion Count and Compact remain unsupported; turn cancellation of auxiliary
operations and production binding are separate gates.

The final Release and optimized UBSan (halt-on-error) builds each passed
all 96 selected native IR, model module and count tests. The selected Python LLM and
architecture regression suite passed 214 tests and 66 subtests; contract
mypy passed 89 files and formal inventory checks passed. Tests use local
loopback only. This tranche did not run full project batches or full TLC,
rebuild the production wheel, or activate any runtime. Sidecar RPC and
Python legacy behavior remain unchanged. Tools, reasoning, multimodal
content, subscription/continuation policies, L1 installation/history
authority and complete native model parity remain explicit gates.

### Typed tool and reasoning stream receipts (all four shapes)

The native model service now assembles ordered Text, Reasoning and ToolCall
parts for Completion, Messages, Responses and Interactions. Standard tool
definitions, assistant calls, tool-result histories and shape-default
thinking policies are projected natively. Tool argument fragments remain
private to each invocation until a stable id/name and a complete object can
be validated. Opaque reasoning/signature evidence stays in the exact
shape-owned replay envelope; assistant replay is checked against the
canonical semantic parts as well as endpoint/model/shape lineage.
Completion's truncated calls retain source evidence without exposing
incomplete calls in accepted semantic parts.

Multiple observations from a single provider event retain their order in
the existing stream slot. The first observation needs no tail allocation.
ABI 4 adds a tool-call identity to ItemCommitted and a redacted flag to
ReasoningDelta. Neither ToolDelta nor ItemCommitted grants tool execution
or L1 acceptance authority. Cancellation clears unconsumed observations,
and only physical lower join settles the semantic terminal. Malformed
arguments, inconsistent final identities or content, missing required
signatures and unsupported features fail explicitly. The three native
counter projections now include supported tool definitions/call/result
histories; unprojectable interaction steps remain refused.

The final Release and UBSan (halt-on-error) builds each passed all 135
selected model-service, IR, tool and count tests. Fixtures exercise fragmented tool argument strings, ordered
tool and reasoning observations, JSON fallback, same-lineage replay,
provider-opaque reasoning without invented text, rejected manipulated
arguments, cancellation of queued receipts, both committed and partial
terminal failures, and count wire parity against the Python codecs.
The selected Python regression suite passed 214 tests and 66 subtests,
contract mypy passed 89 files, and formal inventory checks passed.
These are offline loopback exchanges, with no execution of fixture tools.
No production wheel rebuild or runtime activation, no sidecar changes,
no full project batches or full TLC run. Native Compact, multimodal and
model-specific policies, production mounting and L1 history authority
remain migration gates.

### Scoped frozen L/R wire projection

The isolated native effective-request handoff now uses immutable, stamped L
segment chains and a current R message batch. The native core owns each
control block and the stable Lease read domain; access and lifetime remain
separate. The existing shape bindings compile only newly seen L segments
into resident-owned immutable wire chunks. Warm generation reuses those
chunks directly through the generic libcurl cursor. Adjacent role merges
retain already encoded content blocks; Completion system whitespace that
can be trimmed is stored separately. A replacement or rebind rebuilds its
new projection. Publication is transactional through successful R/root
assembly; an injected storage refusal returns unavailable/not_submitted,
preserves the last cache and never starts transport.

The Release and optimized UBSan (halt-on-error) builds each passed all 160
focused native tests, including 24 L/R tests
covering all four shapes, closed tool segments, same-stamp replacement,
promotion, large boundary items, replay of old requests during replacement,
provenance and failure paths. The UBSan build also enables the pinned Lease's access checking through
consistent NDEBUG removal; a compile-time guard rejects a disabled check.
The initial attempt to override Lease's internal macro emitted a redefinition
warning and was stopped/reconfigured, not counted as checked evidence.
The new split requests match full native
requests byte for byte, and decoded bodies match the supported Python codec
behavior. The selected Python regression passed 269 tests and 134 subtests
(two dependency deprecation warnings); contract mypy passed 89 files and
formal inventory/generated checks passed. The existing, unchanged
Jacquard ResidentPhase specification matched its generator and passed TLC
1.7.4 (11 generated, 5 distinct reachable states, 0 queued). This is a
structural phase proof, not full TLC of all native lifecycles.

Local Generate-admission benchmark on the same Linux AArch64 machine,
Release build, five alternating cold/warm pairs per shape. The fixture is
approximately 1.64 MB with a small dynamic R; all complete upload bodies
are byte-identical. Time excludes fixture IR JSON parsing and provider
response; it includes the local model/transport admission and test chunk
identity tracking. These are medians, not end-to-end agent speed:

| Shape | Full wire bytes | Warm reused bytes | Warm newly sealed bytes | Cold CPU ms | Warm CPU ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Gemini Interactions | 1,635,783 | 1,635,191 | 592 | 18.343 | 0.172 |
| OpenAI Completion | 1,635,723 | 1,635,153 | 570 | 19.322 | 0.175 |
| OpenAI Responses | 1,635,902 | 1,635,274 | 628 | 20.186 | 0.205 |
| Anthropic Messages | 1,635,696 | 1,635,172 | 524 | 18.568 | 0.208 |

The full HTTP body still goes over the network. The current cache copies
a manifest of references, not the frozen payload bytes. No new claims about
whole-Pal PSS, provider cache hits, network bytes or hardware I-cache misses.
This is a derived effective L/R projection, not native HistoryRoot/L1
authority, the production visibility/compiler or compact-install receipt.
Cache markers/span ownership, provider continuation, full split Count,
production mounting and complete converter policy parity remain gates.

The target native-core contract now requires explicit typed outcomes,
exception-disabled compilation and every state machine generated from
Jacquard with corresponding passing TLC. Current exception-driven schema
validation/JSON boundaries and handwritten lifecycle states remain debt;
they are not certified by this test run. The IR has checked human-readable
clang-format output, and compact/human formatter configs support the
single-source review branch workflow. No production wheel rebuild or runtime
activation, no sidecar changes, no full project test batches or full native
life-cycle TLC run.

### Exception-free IR value boundary (ABI 6)

All public IR parse, decode, encode and seal operations now return
`[[nodiscard]] Result<T>` or an explicit validation status. No native IR
business operation throws to signal an invalid input or failed seal. The
same ordered JSON representation, exact integer limits, scoped Lease reads,
sealed L ancestry and request/response schema remain in place. Enum and
raw counter validation also rejects invalid directly constructed native
values. An invalid result cannot publish a partial Ref or masquerade as
empty successful output.

The SAX sink uses explicit rejection and retains syntax, limit and schema
error categories. A newly exposed parser edge case was fixed: nlohmann's
text lexer treats raw NUL as EOF, so the canonical boundary now rejects
raw NUL anywhere in the input rather than silently accepting its prefix.
Escaped JSON NUL is preserved. The four model shapes' top-level parsing
and Count return typed terminal failure with the original error category
and payload-free diagnostic. Malformed HTTP error detail retains the
provider rejection and status. The old nested throwing shape decoders
still use a localized compatibility adapter; ABI 6 rejects stale images.

The Release and optimized UBSan + Lease access-checking model/IR/LR
suites each passed all 194 selected tests, with new
malformed nonstream/stream/Count cases and native schema rejection.
The standalone IR implementation and test driver compiled together with
`-fno-exceptions` and passed 30 canonical/error tests in both Release and
optimized UBSan + Lease-checking configurations, including malformed
UTF-8, raw NUL, duplicate keys, exact integer range and depth/node limits.
An additional deterministic 512-input byte mutation probe (seed
`0x50414c`) yielded 28 valid JSON outputs and 484 explicit rejections,
with no process abort in that probe. The pre-fix/stale standalone binary
failed all three raw-NUL regression cases, as expected; the final rebuilt
binary passed them. The architecture-boundary suite passed 21 tests
(two dependency warnings), and formal inventory/generated checks passed;
no transition relation was changed in this slice, and no full TLC run is
claimed.

An isolated source/object-size comparison uses the final identical
`prompt_ir.cpp` source, GCC 14, AArch64, `-O3 -DNDEBUG -std=c++20`, the
same headers, and only changes `-fexceptions` to `-fno-exceptions`
(the latter also defines the compile-time exception-mode guard):

| Section | Exceptions enabled | Exceptions disabled |
| --- | ---: | ---: |
| Total .text* | 135,140 B | 105,664 B |
| .gcc_except_table* | 5,701 B | 0 B |
| .eh_frame* | 12,576 B | 9,776 B |

The .text reduction is 21.8% for this same-source object comparison,
not a whole-agent speed/size claim or a measurement of hardware I-cache
misses. The currently integrated shared IR/model build retains one
consistent exception-enabled JSON compilation mode. STL/nlohmann/Lease
allocation failure still needs a bounded recoverable allocation design;
the standalone no-exceptions result is not an OOM guarantee. Native-created
open JSON/string values still need a separate canonical serialization admission
audit; the tested SAX boundary does not prove that native producer contract.
No production wheel rebuild, live activation, provider calls or sidecar changes.

### Jacquard-generated WebSocket connection/admission phase

The actual libcurl WebSocket owner now holds a generated
`ConnectionPhase` rather than a mutable handwritten phase enum plus
an independent stopping flag. One Jacquard DSL defines Fresh, Upgrading,
Open, detached Closed and admission-closed Stopping. A typed successful
upgrade event carries Curl completion, HTTP 101, active socket and
attached-handle evidence; its explicit runtime guard must accept all
four fields. Dispatch never calls Curl/libuv or a receiver. The generated
machine commits the phase before effects and all teardown events are
checked for totality at compile time. Repeated Stop cannot reopen
admission or duplicate cleanup. The separate operation slot/result/close
handle lifecycle remains explicit migration debt, as do the existing
transport exception paths.

The standalone phase driver really compiles with `-fno-exceptions`,
checks 95 state/event/receipt combinations and exercises delayed
successful upgrade after Stop. CTest passes. The generated
WebSocketPhase.tla/cfg exactly match the pinned Jacquard emitter;
TLC 1.7.4 passed the structural model (13 generated, 6 distinct) and
the lifecycle history model (21 generated, 12 distinct), with no
unfinished states. Three generated DSL mutants produced the required
`OpenAfterVerified`, `DetachedNoReopen` and `StoppedAbsorbing`
counterexamples. This proves the accepted-event topology and declared
history invariants; it does not magically prove Curl or business guards.
The repeatable verifier checks the approved TLC jar hash and generates
all mutants in private temporary files.

Release and optimized UBSan (halt-on-error) each passed all 36 standalone
HTTP/WS/FF/resident/bridge tests, with 16 Portal-live cases initially
skipped because a matching private live module was not supplied.
The Release private Portal live module was then rebuilt successfully
and the expanded suite passed all 52 tests without skips. The UBSan
run did not load that non-sanitized live module. Existing Portal CPython
type initializer compiler warnings remain visible. New loopback tests
exercise fresh probe, pre-upgrade cancel/busy admission, duplicate Open,
upgrade refusal, peer close, delayed handshake shutdown, permanently
closed admission and the same still-open connection's usability.
Root formal inventory/generated checks also passed; full project TLC
and the unrelated model-service suite were not rerun in this tranche.
The private module was neither installed nor activated; no running Pal,
runtime root, sidecar or real provider was touched.

### Production HistoryRoot cut authority (first ordered migration tranche)

One selected metadata owner now owns incarnation, cut ID/position/revision
and left replacement generation. The native CutAuthority validates typed
expected and replacement stamps and uses a Jacquard-generated
Idle/Prepared reservation machine. Prepare moves the already-allocated
stamp into its single slot, read observes the old committed stamp,
publish/abort consumes the exact non-recycled ticket. Wrong-owner,
stale, busy, wrong-ticket and invalid transitions return explicit
status receipts. The standalone driver builds with `-fno-exceptions`
and passes Release and optimized UBSan checks.

The Portal live extension exposes a typed owner-local HistoryCut object
with precise 64-bit counter converters, not JSON or a cross-thread hop.
Native bootstrap can explicitly choose it with
`PAL_NATIVE_HISTORY_CUT_PILOT=1`; the selected MemoryService/HistoryRoot
does not retain duplicate Python cut/incarnation/generation fields.
Borrowed contexts construct independent owners. Missing declared native
capability fails explicitly, and the ordinary/Python rollback path
retains the legacy metadata owner. The physical L1 turn store and compact
run/candidate/terminal archive remain Python authorities in this tranche.

The existing physical store now supports a narrow root-owned publication
seam: validators and final business guards run before mutation, changed
preparation input refuses, and the reserved cut publishes before
ownership listeners. Store-validator refusal aborts the reservation;
the old cut and payload remain intact. Reentrant R mutation is not
overwritten, reset refusal does not prematurely cancel the live compact
run, and a prepared submission must match its actual closed physical
prefix rather than claiming a forged target. Late budget-guard changes
cannot overwrite a newer cut or altered source. These checks preserve
the existing authority and avoid adding a second L1 payload store.
No ordinary external callback runs inside the native state machine.

The exact generated HistoryCutTxn relation matched its emitter; TLC
checked 6 generated / 4 distinct states. The abstract publication model
checked 10 generated / 7 distinct states. Generated early-publish and
overlapping-reservation mutants both produced the required
NoIllegalPublication counterexample. This verifies accepted reservation
ordering and modeled publication history, not arbitrary physical-store
guards or allocation failure. The verifier checks the approved TLC jar
hash and never changes the committed DSL for mutants.

The final existing HistoryRoot conformance suite selected the actual
native owner and passed 103 tests plus 7 subtests. The legacy/selected
projection regression passed 123 tests plus 7 subtests before the final
reset-failure refinement; the final focused reset/history suite passed
78 tests. Contract mypy passed 89 files, architecture boundary tests
passed 21 tests, and formal inventory/generated checks passed. An initial
dynamic-access check refused two reflective feature probes; they were
removed in favor of explicit typed attribute contracts, not allowlisted.
The private Portal extension was rebuilt and the final live/history
suite passed all 44 tests, including real bootstrap/loopback turn and
checkpoint with both owner selections. Existing Portal
CPython initializer and Python dependency deprecation warnings remain.

The remaining HistoryRoot/L1 stage now concerns actual typed turn/message
ownership, native compact lane/terminal arbitration and connecting the
production visibility/projection to the sealed left chain. The native
metadata pilot has not yet removed Python payload storage or been measured
for net memory/latency savings; metadata reads are small typed crossings.
The integrated Portal extension and allocator failures still need the
global exception-disabled/allocation contract. No installed runtime,
live Pal host, real provider, sidecar or runtime root was changed.

### HistoryRoot native compact-run arbitration (second HistoryRoot tranche)

The selected owner now owns run admission, unique run IDs per incarnation,
candidate identity, generated phase and terminal outcome. The same
CutAuthority admits a run against an expected owner stamp; only a READY
run with the exact candidate ID may reserve an installation. It rejects
generic install, a second live run, frozen-cut promotion/restore, duplicate
READY, terminal rewrites, stale identity, and foreign threads. Run records
are owner-local map values, with observers confined to the owner and
reservation lifetime. There is no cross-thread mutable run sharing.

The prepared installation does not freeze cancellation. A validator or
deadline guard may cancel/fail the run while the cut is still reserved.
Final prepublication admission then refuses, and abort releases the slot
without changing the cut or physical history. When install wins, both the
Jacquard run and cut machines dispatch and the new cut/revision/generation
publish in the same native no-allocation, no-callback section. Reset
cancels the live run and discards the archive with the incarnation change,
returning an explicit retired-run receipt. Late events cannot rewrite a
terminal decision. Old Python run views keep immutable receipts even after
reset and intentional token reuse; retiring them drops the captured turns,
candidate object and owner reader. The legacy path implements the same
owner port; the native path never writes a parallel Python phase. The
Python payload/guard facade remains responsible for actual closed source,
deadline, right preservation and summary construction. The opt-in flag
now requires the additive HISTORY_RUN_ENABLED capability in addition to
HISTORY_CUT_ENABLED, so an older cut-only module cannot silently fall back.

The new CompactRunPhase was generated from its Jacquard DSL and checked
against the pinned emitter. Actual TLC passed the phase topology (7
generated / 5 distinct states), terminal/candidate safety (7 / 7) and the
coupled generated run/cut reservation model (16 / 15). Three generated
DSL mutants (commit before READY, rewrite cancelled to failed, duplicate
READY) and one split-effect mutant (cut publication without run commit)
produced the expected CommitFromReady, OneWinner, CandidateOnce and
AtomicWinner counterexamples. The coupled model bounds one run and one
abstract replacement: it is not a proof of arbitrary runtime identity
guards, physical Python effects or allocation failures.

The exception-disabled history driver passed Release and optimized
UBSan, including admission, candidate conflict, cancel during reservation,
commit and reset receipts and wrong-thread refusal. The rebuilt private
Portal extension passed 53 live/history/runtime/control tests. The
existing native-owner conformance suite passed 103 tests plus 7 subtests.
The legacy suite passed 118 tests plus 7 subtests, with 18 native-only
cases skipped (those were exercised in the private live suite).
Contract mypy passed 89 source files, architecture tests passed 21, and
formal inventory/generated checks passed. Runtime tests directly check
candidate binding, cancellation/failure reentry during store validation,
reset receipt lifecycle, stale native archive, and explicit missing
capability. The native publish itself does not allocate; Portal/CPython
receipt conversion and STL admission allocation have not yet been made
globally allocation-failure-safe. No speed or memory savings are claimed
for this metadata tranche. The remaining L1 work is native typed payload
authority and production projection mounting; the sidecar RPC contract,
installed runtime, live host and selected runtime root stay untouched.

### Native L1 base-record ownership (x86-64 continuation)

The new Debian Ryzen 5 7640HS host holds both migration branches and all
four dependency pins. The private Python environment and native CMake
build were rebuilt from source; no old ARM binaries were reused. The
standalone cut/compact driver compiled with exceptions disabled and ran
on x86-64. This tranche adds a selected physical base-record backend:
native TurnTable owns ordered typed Turn values with sealed IR batches,
metadata, state, turn revision and a separate nonrecycled record token.
The table has its own owner-local ordered nodes and identity index.
The compatibility Python facade holds only weak immutable views keyed by
the native record token, not a second owning payload table. A held view
keeps identity, and a cold read recovers the actual native value.
Lossy Python-only canonicalization is refused explicitly.

Native publication prepares detached candidates before validation.
Jacquard TurnPublication permits Prepared→Published or Discarded;
an owner-epoch CAS rejects staleness after reentrant publication.
Prepared nodes allow append splice/merge, single replacement by move,
and full replacement by swap without allocation in native publish.
A native consumer can acquire the sealed message batch directly without
serialization; the batch remains valid after replacement. The existing
Python streaming overlay, closed-prefix/content guards, continuity and
visibility remain in place. Base records and cut/run authority
coordinate through the existing synchronous publish-before-listener
seam; neither claims to verify arbitrary external payload guards.
Borrowed contexts, transcript setters and checkpoint restoration retain
the selected storage backend with an independent table.

Native bootstrap activation is explicitly opt-in:
PAL_NATIVE_HISTORY_PAYLOAD_PILOT=1 selects native cut/run and base payload
together, with explicit feature refusal. The optional native wheel
build PAL_BUILD_NATIVE_HISTORY_PAYLOAD=1 requires the pinned Lease root
and carries libpal_native_ir beside its Portal extension. The x86 wheel
was extracted into an independent directory and imported, confirming
$ORIGIN RUNPATH and that the loaded IR library came from the relocated
wheel. No installed runtime or sidecar was changed.

The exact generated TurnPublication relation matched Jacquard's
emitter. Actual TLC passed the phase model (3 generated / 3 distinct
states) and two-overlapping-candidate CAS model (11 / 11). Removing CAS
or reopening a discarded candidate yielded the required NoStalePublish
and TerminalImmutable counterexamples. The abstract model bounds two
candidates at one epoch; it does not prove arbitrary physical effects.
The independent -fno-exceptions driver passed Release and optimized
UBSan with Lease checking. The selected native payload/cut conformance
suite passed 165 existing tests, and the private runtime/Portal/history
suite passed 59 tests including actual bootstrap with legacy, cut-only
and payload selections; the additional direct protocol-guard test also
passed. Nine tests ran against the relocated wheel, including actual
bootstrap. Contract mypy (89 files), architecture (21 tests)
and formal inventory passed. The matching legacy regression passed 148
tests, with 22 native-only cases skipped and covered separately by the
private extension tests.

Local separate-process benchmark, 500 settled turns / 8,000 messages
of approximately 1 KiB text each, identical imported modules: Python
base-owner admission 30.9 ms, compatibility reads 0.271 ms, incremental
PSS 12,368 KiB; native base-owner admission 169.1 ms, compatibility reads
81.2 ms, incremental PSS 13,000 KiB. These are one local workload and
not a whole-Pal benchmark. Weak cold Python views still pay canonical
materialization and allocation costs; this isolated slice has **not**
saved PSS or improved compatibility-read latency. The next gate must
move effective L/R visibility and model consumption onto sealed native
batches rather than rescanning/materializing frozen L. The pilot remains
opt-in pending that work and a matched workload benchmark.

### Native L1 streaming-round ownership

The existing selected TurnTable now owns each streaming assistant draft
and its base batch, prefix length, cached closed-prefix tool-call IDs,
visible revision and nonrecycled token. The generated HistoryRoundPhase
defines Start, Update, Advance and Retire. Starting/advancing validates
the prefix exactly once. Subsequent fragments validate only the current
assistant value and the already indexed call identities, move the draft,
invalidate its derived snapshot, and advance the table epoch. A detached
candidate prepared before a fragment is stale; reentrant R cannot be
overwritten. A replace/reset retires old rounds before splicing/swapping
prepared nodes. A static nothrow check correctly refused assignment of
a Record containing Jacquard's generated machine, so publication now
splices the prepared record node instead of assuming machine assignment
is noexcept. Draft/turn move and record destruction contracts are
statically checked.

The legacy Python backend retains its own overlay; selected native L1
does not. Python weak record/prefix/message views preserve held snapshot
identity, and release of every Python view does not drop the native
draft. Snapshot/continuity/business guards remain compatibility effects.
The native project_messages port returns a pinned immutable base batch,
prefix length, optional current draft and revision without flattening;
stream_assistant_value accepts a sealed message batch without JSON.
Explicit full snapshots can still allocate/copy, and the existing
Python model ingress still serializes only the changing message.
The new HISTORY_ROUND_ENABLED capability is required together with
the payload pilot, so an older base-only wheel cannot silently select
mixed round ownership.

The exact Jacquard-generated phase matched its emitter; actual TLC
passed HistoryRoundPhase (12 generated / 5 distinct states) and
HistoryRoundSafety (12 / 5). Generated update-before-start and
retire-leaves-open mutants produced LegalRoundEvent and DraftCoherence
counterexamples. The model verifies topology/draft coherence, not
arbitrary call-ID guards or payload allocations. The Release and
optimized UBSan/Lease-checking exception-disabled table drivers passed,
including typed direct fragment admission, split-batch identity,
immutable old snapshots, re-anchor/settle, stale-candidate refusal,
reset and late-fragment refusal. The existing native-selected
conformance suite passed 174 tests. The equivalent legacy run passed
149 tests with 25 native-only skips; actual private live/Portal/runtime
suite passed 63 tests. Mypy (89 files), architecture (21 tests) and
formal inventory passed. A new payload-enabled x86 wheel was extracted
and its origin-relative IR library verified; 13 tests passed against
the relocated copy.

Release native_round_benchmark on this 7640HS host, 50,000 small
typed assistant updates including sealing the incoming one-message
batch: 100-message prefix 0.166 microseconds/update; 10,000-message
prefix 0.169 microseconds/update. Both retained the exact same base
batch. This synthetic short-text workload excludes Python, HTTP/SSE,
provider latency and growing cumulative responses; it is evidence
of the intended prefix-size-independent update path, not a whole-Pal
speed or I-cache claim. The existing 1,000-fragment Python integration
test observed zero Python historical protocol scans on native selection.
Next mount effective visibility/projection and the model service on this
typed base/draft surface so the remaining Python conversion is not on
the hot path. No installed resident, runtime data or sidecar changed.

### Native Execution dispatch generation

This execution tranche moves the immutable routing relation, not the
author-authored handler. DispatchIndex validates a typed generation
manifest and owns average-O(1) alias and canonical/target indexes.
Direct/indirect and exact published native-function model selection
return typed receipts, including wrong-mode and unknown outcomes.
Model intent and alias slot are selected in one native lookup and one
Portal crossing. Target discovery uses the precompiled sorted target
group. Slots are checked against the same generation's Python record
and binding tuples; a native refusal never falls back to the Python
routing maps. The maps remain read-only descriptive inputs for discovery
and the existing Python generation compiler.

Native bootstrap selects this backend explicitly with
PAL_NATIVE_EXECUTION_PILOT=1 and EXECUTION_ROUTES_ENABLED=1. It is
available in both a minimal native extension and an HTTP/IR-enabled
extension. Registry mount/replacement/withdrawal compiles its candidate
with the current generation's selected factory before publishing; a
failed candidate leaves the old authority intact. In-process Bunshin
scoped/private generation compilation and implementation adoption
retain that factory. An old route snapshot remains readable but the
unchanged live-admission check still rejects a withdrawn handler.
A new regression initially caught a missing factory propagation in
unmount; that path was fixed and the full selected suite rerun.
There is no new native state machine here: the table is immutable.
The existing Python binding admission, lifecycle gate, worker drain,
author-specific Pydantic/MCP validators, handler/output effects and
sidecar RPC are not silently replaced. A native lifecycle migration
requires its own generated Jacquard topology and actual TLC checks.

The standalone route driver passed exception-disabled Release and UBSan,
including malformed/duplicate manifests, exact model mode, immutable
old generations and concurrent read-only calls. The final native-selected
Execution conformance suite passed 174 tests; the legacy suite passed
165 with 9 native-only skips. The actual private native runtime/Portal
suite passed 42 tests, including independent native Execution selection
and selection together with native history in real bootstrap/loopback
tests. A separate build with both IR and HTTP disabled passed the 10
direct native route tests. The additional model-function visibility test
also passed against the actual Runtime; the relocated native wheel
passed 16 route/bootstrap tests. Contract mypy passed 89 files, architecture
checks passed 21, and existing formal inventory passed. No new TLC proof
is claimed for unchanged Python lifecycle machinery.

Local Release route benchmark on the 7640HS, one million deterministic
existing-alias queries per case: at 100 aliases, direct 8.64 ns and
model select 8.59 ns per query; at 10,000 aliases, direct 11.53 ns and
model select 11.73 ns. These are native immutable lookup timings only,
not Python-crossing, handler, sidecar latency, PSS or I-cache evidence.
The route index is opt-in pending further native consumer/lifecycle
work. No installed resident, runtime data, sidecar transport or actual
tool permissions changed.

### Native Execution lifecycle admission

The optional native host gate replaces the Python condition and
thread-pool acquisition waiters with one FF/libuv owner. Its only mutable
business authority is owner-local: occupancy, a writer-preferred queue,
and one-use tickets. Producer credit and closing bits protect the bounded
FF transport, with distinct completion capacity so a full request
queue does not prevent its owner from releasing. The Portal adapter sends
an exact typed grant over a receipt socket; it never runs Python on the
native owner. Undeliverable grants are reclaimed and a live gate refuses
to close. Async task reentry and cancellation/drain behavior are
preserved. Actual Python handler workers still join before lease release.
The gate is a separate native thread while synchronous Python callers
can block the Python event loop. Registry pointer publication and binding
revocation remain one existing Python transaction; migrate them together
rather than adding a separate crossing for each binding liveness read.

Select with PAL_NATIVE_EXECUTION_GATE_PILOT=1 (also selects the immutable
native route index) and EXECUTION_GATE_ENABLED=1. Shutdown explicitly
joins the host gate after module shutdown. Adoption of a replacement
Execution implementation keeps the same host gate. The portable default
is unchanged; no live resident or sidecar was restarted or modified.

Jacquard generation matched the exact emitted ExecutionGatePhase and
ExecutionGateTicket relations. Actual TLC completed successfully:
occupancy topology 17 generated / 7 distinct states; bounded occupancy
safety 107 / 42; one-use ticket topology and safety each 4 / 4.
Mutants with the wrong writer phase, queued release, released ticket
regrant and reader bypass each violated the intended safety invariant.
The occupancy model bounds active readers and pending writers at two;
it does not establish arbitrary runtime guards, FF transport delivery,
OS I/O or actual worker completion.

The exception-disabled native driver passed in Release and optimized
UBSan, including four concurrent producers, writer choice, lost receipt,
duplicate release, abandonment, capacity-one completion and busy close.
Native-selected existing Execution tests: 192 passed. Legacy: 184 passed,
8 native-only skipped. Actual private native binding/runtime suite:
45 passed. Minimal extension without HTTP or IR: 20 gate/route tests
passed. A full HTTP/IR-enabled wheel was built and relocated (RUNPATH
$ORIGIN); 28 gate, route and runtime/bootstrap tests passed against that
extension. Contract mypy passed 89 files, architecture checks 21, and
root formal inventory checks passed. The full project batches and full
project TLC suite were not run. STL, FF and Python allocation exhaustion
and exception-disabled compilation of the entire extension remain debt.

Uncontended empty acquire+release, measured on the Ryzen 7640HS, Python
3.13 and Release native extension. Each backend/mode ran in a distinct
process, 500 warmup iterations plus five trials of 5,000 operations;
median wall time per acquire+release: Python sync 1.00 us, native sync
21.14 us, Python async 29.08 us, native async 25.03 us. The synchronous
compatibility path now crosses to another owner and pays for its receipt
and FF round trip; it is not a speedup. Async avoids a blocking pool
waiter and was about 14% lower latency on this empty workload. These
figures are not representative of tool execution latency or saturated
admission, resident PSS, CPU use or I-cache footprint. The main purpose
of this slice is ownership and lifecycle safety, with nonblocking
admission under contention.

### Native Execution registry publication and guarded mount admission

The new opt-in PAL_NATIVE_EXECUTION_REGISTRY_PILOT selects the existing
native route/gate ports plus generation revision and mount authority on
the *same* FF owner lane (EXECUTION_REGISTRY_ENABLED=1). There is no
second worker or per-binding Python live flag. The native owner issues
non-recycled mount numbers; a complete candidate membership is validated
against the expected revision and successor before an atomic swap of
the relation. Prepared mounts are uncallable; private mounts cannot
enter the published set. A revoked current member may remain as
descriptive metadata but is never reactivated. Removed and discarded
identities are reclaimed rather than stored forever. Python retains the
immutable callback/schema payload and its existing capture/publication
lock; the native transaction is the logical authority, not a second
mutable Python registry. This does not transfer the callback/schema
objects or the compiler itself to C++.

The ordinary guarded invocation now submits its mount together with
its existing gate ticket. The owner checks the mount when granting
the lease, so queued withdrawal refuses without a handler admission
or another liveness round trip. Already granted leases drain normally;
a terminal refusal needs no abandon command. Nested/owner-managed
calls require an exact mount check but do not acquire a second lease.
Extension staging is prepared only; stale-base publication is refused.
Failed-activation restoration uses fresh tokens and the current
generation, including unrelated intervening mounts. A private snapshot
on a selected native runtime can borrow current tokens without publishing
a new revision. Independently created scoped runtimes keep their
own backend selection. Sidecar RPC and policy are unchanged.

Jacquard emission matched ExecutionMountPhase. Actual TLC passed the
phase topology (6 generated / 4 distinct), the single-token safety
model (6 / 6), and the atomic registry model (1319 / 297). The last
model bounds two issued tokens and two committed revisions. It composes
two instances of the generated relation and checks revision CAS,
membership coherence, atomic withdrawal, no revival and grant-time
liveness. The four mutants (revival, stale CAS, omitted withdrawal,
stale grant) produced the expected counterexamples. The four earlier
gate/ticket TLC models and their four mutant checks also passed.
This is not a proof of arbitrary runtime guards, transport delivery,
Python payload identity or worker completion.

The -fno-exceptions native gate/registry driver passed Release and
optimized UBSan. Registry-selected existing and new conformance cases:
444 passed; gate-only selection: 444 passed; portable selection:
423 passed, 21 native-only skips. Real private native runtime and
Portal tests: 61 passed; minimal extension without HTTP/IR: 34 passed.
The rebuilt, relocated full HTTP/IR-enabled wheel (RUNPATH $ORIGIN)
passed 44 direct gate, registry, route and loopback/bootstrap tests.
Contract mypy passed 89 files, architecture checks 21, and root formal
inventory passed. The full project test batches and full project TLC
suite were not run. Normal STL/Portal/CPython allocation failure and
whole-extension exception-disabled builds remain explicit debt.

Matched local no-op direct tool invocation, both modes using the
same Release native extension and native dispatch: 300 warmup calls,
five trials of 3,000 calls in separate processes on the 7640HS. Median
wall time per invocation: gate-only sync 41.14 us, registry sync
38.23 us; gate-only async 90.57 us, registry async 85.96 us. The
fixture includes Python validation and the existing worker join,
but no real tool I/O. These are small local improvements, not a
claim for production throughput or PSS. For the two successive full
wheel extensions, .text was 864,232 and 907,496 bytes respectively
(+43,264 bytes, about 5%); I-cache events were not measured.
No running host was restarted or installed configuration modified.

### Native Execution compatibility worker claim and settlement

The optional PAL_NATIVE_EXECUTION_WORKER_PILOT selects native
route/registry/gate and worker authority together
(EXECUTION_WORKER_ENABLED=1). The existing FF owner issues a bounded,
nonrecycled worker reservation before async-to-sync callback submission.
An exact granted parent ticket is pinned until settlement, so release
and abandonment refuse while *any* attached worker remains. Task-local
parent identities cannot be borrowed by child tasks through inherited
context; a detached owner-managed worker still pins host close.
The original integer gate configuration has zero worker capacity;
worker-enabled configuration reserves additional bounded FF ingress
credits without a second native owner/thread.

Queued claim and cancellation now serialize on the FF owner.
Cancellation of a running callback is only a signal; it cannot
produce a terminal completion. The compatibility ThreadPoolExecutor
continues running Python handlers. A signal-only asyncio notification
wakes the caller from the actual concurrent Future; it does not carry
the raw exception or determine completion. Returned, raised, skipped,
executor-cancelled, failed submission and failed claim observations
are distinct typed receipts. The native owner accepts the matching
terminal phase exactly once and detaches its exact parent only then.
A callback return alone, a cancelled waiter, or duplicate settlement
does not release the fence. Repeated cancellation drains actual
completion before propagating the original reason; late worker
failures remain redacted diagnostics and unstarted returned coroutines
are closed. An explicit cancel-command failure still drains the actual
worker and preserves the failure as the cancellation cause.
Inline synchronous calls and genuine async callbacks remain existing
effects. This is native worker-result settlement, not native tool
output/effect normalization, L1 result commit or ownership of the
actual Python callback executor.

Jacquard emission matched ExecutionWorkerPhase and the parent
ExecutionGateTicket. Actual TLC passed the worker topology
(8 generated / 6 distinct states) and combined worker/parent safety
model (47 / 37). The bounded model composes one worker and one granted
parent; external actual executor observations are explicit guards.
Four mutants (claim after cancellation, cancellation as completion,
settlement before executor exit and premature parent release) produced
the expected invariant counterexamples. The earlier gate and registry
models and their mutants were rerun and passed too. Multiple attached
workers, detached host-close fencing, invalid receipts, exact identity,
and delayed real executor completion are separately tested.

The exception-disabled native driver passed Release and optimized
UBSan. Worker-selected and registry-only conformance each passed 516
tests, with one environment-dependent case deselected. The portable
suite passed 486, skipped 30 native-only cases and deselected the same
case. The excluded rg_no_match test was run first on worker and
portable selections: both returned shell status 127 instead of 1
because rg is not available on the shell runtime's PATH. No test or
runtime PATH was changed to hide that baseline. Actual private native
Portal/runtime tests passed 73, including an actual async-to-sync
callback mounted on the worker-enabled bootstrapped host. Minimal
extension without HTTP/IR passed 44 tests. The rebuilt and relocated
full HTTP/IR-enabled wheel (RUNPATH $ORIGIN) passed 56 tests.
Contract mypy passed 89 files, architecture checks 21, and root
formal inventory passed. Full project test batches and full project
TLC were not run. General allocation-abort/exception-disabled build
debt of STL, Portal and CPython remains.

Matched local no-op async-to-sync tool invocation on the 7640HS,
using the same Release extension and native registry, 300 warmup calls
plus five trials of 3,000 calls per mode in separate processes:
registry-only 100.05 us median; worker-enabled 111.83 us. The new
compatibility worker protocol adds prepare, claim and settle crossings;
it is not an empty-call speedup. The goal of this tranche is actual
lifecycle ownership and fail-closed retirement, not a throughput or PSS
claim. The successive full wheel extensions' .text sections were
907,496 and 926,184 bytes (+18,688, about 2%); I-cache events were not
measured. The worker-enabled gate also reserves more FF ring slots
for bounded completion ingress. No running resident, runtime data or
sidecar contracts were changed or restarted.

### Native immutable Tool Result settlement policy

The optional PAL_NATIVE_EXECUTION_RESULT_PILOT selects native result
rules together with the previously verified route/gate/registry/worker
ports (EXECUTION_RESULT_ENABLED=1). A captured generation's records
retain the selected result rules through mount, withdrawal, adoption
and private/scoped compilation. An invalid policy is refused before
candidate publication. The native policy itself has no FF thread,
JSON dependency or mutable operation state.

One typed ResultPlan determines the route for returned, missing-receipt,
owner-failed/rejected, exception, built-in and prevalidated-complete
observations. It includes the valid-output effect and the effect/retry
for an authored output-validation failure, so there is no second
policy interpretation on that failure. Explicit effect receipts and
owner retry overrides preserve their meaning; output validation cannot
establish or erase an effect. Missing required effect receipts refuse
before running the validator. Pretyped failed/rejected results remain
owner-authored, pretyped completions are not revalidated, and a known
applied effect contradicting a no-effect declaration is reported.
Pydantic/MCP author validation, raw Python payloads, diagnostics,
presentation/redaction, delivery/budget/snapshot effects and L1
publication remain at their existing boundaries. No sidecar changes.

The existing Prompt IR ir::Effect enum moved to a lightweight header
with its original type identity and ordinals. Portal converts exact
discrete facts and receipts, not JSON. An immutable native policy cache
(128) and bounded typed receipt cache (256) reuse pure plans for
identical facts; no callback payload or per-invocation state enters
these caches. A cache hit does not cross Portal. The portable reducer
is a deliberately separate rollback implementation, never a native
fallback.

The stateless C++ reducer is constexpr and has no generated state
machine. Its exception-disabled Release and optimized UBSan driver
passed compile-time and runtime checks over 86 policy combinations and
5,676 returned/owner failure plans. The actual Portal parity tests
compare all 8,772 appropriate combinations across returned, owner
failure, handler error, built-in and prevalidated sources. Invalid
policy/fact/domain tests, exactly-once authored validation, absent
receipt ordering, successful receipt reuse, generation propagation,
and failed candidate retention passed. This is exhaustive for the
declared finite value domains, not a proof of Python validator behavior
or physical effects. No new Jacquard topology was introduced or
changed; the earlier lifecycle TLC evidence remains applicable.

Native-selected and worker-only conformance each passed 807 tests;
portable passed 764, with 43 native-only skips. The same previously
confirmed shell rg-no-match environment case was deselected from
each selection (both native and portable status 127 on this machine).
Actual private native runtime/Portal/history tests passed 98,
including bootstrapped result-pilot selection. Minimal extension
without HTTP or IR passed 58. Rebuilt relocated full wheel (RUNPATH
$ORIGIN) passed 72. Because the shared effect header also serves
shape modules, the no-exception prompt IR driver passed 30 tests;
rebuilt shape/model service, tool/item, count and projection suites
passed 164. The native no-exception turn table passed Release and
UBSan. The expanded strict contract mypy inventory passed 91 source
files, architecture checks 21, and root formal inventory passed. Full
project test batches and full TLC were not run.

Matched local 7640HS benchmark, same Release native extension and
worker/gate/registry on both full-call paths, separate processes.
For repeated identical result facts (3,000 warmup, five trials of
100,000 plan decisions), portable 734.29 ns and cached native
232.52 ns median per plan. For empty real tool invocations (300
warmup, five trials of 3,000), portable vs native-result sync
39.51 vs 39.14 us and async 113.17 vs 111.16 us median. The
standalone plan figures measure warm cache reuse; the full-call
difference is small relative to compatibility/worker costs and trial
variation. These are not production throughput/PSS figures. The
successive full wheel .text sections were 926,184 and 935,848 bytes
(+9,664, about 1%); I-cache events were not measured.
No running resident was installed, restarted or reconfigured.

## Execution output geometry and presentation slice

`PAL_NATIVE_EXECUTION_OUTPUT_PILOT=1` selects immutable, generation-captured
native output rules and implies the preceding result, worker, registry,
gate and dispatch pilots when the native resident is selected. The Portal
contract receives only numeric Unicode code-point geometry, file-delivery
span counters, and discrete presentation facts. It returns a typed preview,
projected evidence and a metadata bitmask; it never receives text, a
snapshot path, Python callback payloads or credentials. CPython slices the
original Unicode string, while existing snapshot ownership, atomic file
effects, facade validation and diagnostic redaction remain in Python.
There is no change to sidecar RPC or ownership.

The complete source proof is checked before projection. Malformed evidence
cannot yield partial edit authority; the original operation outcome and
complete snapshot survive proof refusal. A preview error is reported
explicitly with full original output and no derived file authority, not
by invoking the portable implementation. The tiny-budget fact envelope
retains its prior observable behavior without claiming source coverage.
The runtime reuses existing complete snapshots where applicable and avoids
unnecessary UTF-8 encoding/hashing when no attachment can match. A
bounded 128-entry cache reuses pure native presentation receipts.

The exception-disabled Release and optimized UBSan drivers passed. Nine
native output tests include 6,561 Unicode layout combinations, valid
legacy span parity, finite metadata combinations, invalid proof receipts,
snapshot preservation, and an explicit absent-capability refusal.
The selected native execution and delivery conformance suite passed 906
tests without deselection. The minimal native extension passed 67 tests
and the relocated full wheel passed 83. Strict mypy passed 93 contract
source files; 21 architecture checks and root formal inventory passed.
This is a stateless reducer, not a new state machine; it introduced no
Jacquard topology or model change.

The first complete four-batch run uncovered pre-existing fixture and
environment issues, separately addressed by 1ac15a88: the evaluation
catalog now has its actual dispatch contract, shutdown exercises the
real lifecycle, edge tests distinguish domain rejections from failed
RPC receipts, nested reference tests use package-relative fixtures,
and capture retention no longer depends on distinct filesystem mtimes.
Local shell dependencies include ripgrep and tree; the verifier script
uses the installed python3 interpreter. Short isolated temporary roots
avoid AF_UNIX path-length false failures. A detached 395ed919 baseline
reproduced all nine remaining short-root failures before those fixes.
The repaired focused cases passed 18/18, and the discovery tests 11/11.

Four final-code CI batches ran concurrently with the live extension,
all native HTTP/WS/prompt-IR drivers and shape builds enabled:

| Batch | Passed | Skipped | Initial failure |
| --- | ---: | ---: | --- |
| core-a | 2,870 | 9 | 0 |
| core-b | 2,678 | 12 | 1 |
| bunshin-a | 1,809 | 36 | 0 |
| bunshin-b | 1,581 | 52 | 0 |

The single remaining core-b failure was a default service-log-root test
inheriting the isolated runner's PAL_LOG_ROOT. 32e1cec3 fixes only the
test environment; all 13 service-generation tests then passed with the
same override. Thus 8,939 batch cases passed including that re-run,
with 109 initially skipped. The eight pinned Bunshin formal suites
were separately executed with TLC: 64 passed. Node.js was installed
locally and all 16 browser-network evaluation cases passed, recovering
eight initial skips. The standalone native CTest suite passed 21/21.

The optional legacy isolated-demo differential sink was also built and
run with its pinned dependencies (not substituted with mocks).
It reports 13 failures and one pass, precisely the same set of failing
cases as a separately built detached 395ed919 baseline. These are
existing evidence/observable trace differences, not a new output-slice
regression; the comparator and reference business behavior were not
changed. In particular, the overall optional sink is not certified
passing. Of the initial batch skips, 23 remain outside the above
supplementary runs: one unsupported shape projection, six optional
pal-shell-native plugin tests, six real-provider/token-spending tests,
and ten cases in the pre-existing untracked Rust transport experiment.
No API credentials were used for real-provider tests.

After the batches finished, a matched Release benchmark reused the
same native dispatch, gate, registry, worker and result backend on
both paths, changing only the output rules. Separate processes,
CPU affinity 2-5, five trials per case, median:

| Operation | Portable output | Native output |
| --- | ---: | ---: |
| Warm discrete presentation plan (100,000/trial) | 1,143.72 ns | 184.02 ns |
| Head/tail layout (50,000/trial) | 855.26 ns | 1,572.62 ns |
| Spill without spans (10,000/trial) | 1,559.50 ns | 2,709.56 ns |
| Spill with 1,000 spans (300/trial) | 301.37 us | 507.88 us |
| Full empty synchronous tool execution (3,000/trial) | 49.29 us | 47.62 us |
| Full empty asynchronous tool execution (3,000/trial) | 125.05 us | 122.02 us |

Cached native presentation avoids repeated Python policy work. Numeric
geometry alone has more compatibility-boundary overhead than Python
at this slice; in particular, Python-owned span objects still require
tuple conversion and validation. Moving ownership, not multiplying
crossings, is the next performance opportunity. These are synthetic
local timings, not production throughput, resident memory, or
I-cache measurements. Successive relocated Release wheel extension
.text sizes were 935,848 and 953,960 bytes (+18,112, about 1.94%).
No running resident was installed, restarted, or reconfigured.

## Immutable native discovery catalog and schema views

`PAL_NATIVE_EXECUTION_CATALOG_PILOT=1` selects the generation-bound
catalog together with the preceding Execution pilots. It owns the
compiled search rows, complete read-tool contracts, provider schema
records and visible owner directory. The author compiler still runs
Pydantic/MCP and guidance validation, including conditional vocabulary
and owner-alias collisions. It passes normalized filter facts and
author-compiled opaque JSON data once at candidate construction. Native
build, missing and invalid-request results are distinct typed receipts;
there is no new RPC format or alternate admission authority.

C++ sorts immutable aliases and tags, selects visible aliases for all
supplied filters and returns global exact-alias and available-domain
evidence. The Python lexical/purpose/intent/fuzzy ranker retains only
the metadata it consumes; it does not own the full search projections.
Directory browsing does not transfer those projections at all.
Only hits/suggestions resolve their complete catalog rows. Full schema
reads no longer cross the dispatch/handler map. Read and compatibility
mapping views pin the exact generation object, including after registry
replacement, without a cyclic Python owner reference. A candidate
refusal does not publish or revoke the existing mount. A missing
published projection is an explicit invariant failure, not an empty
result. The factory propagates through replacement and private/scoped
generations.

The cold provider-schema compatibility batch was initially expensive:
approximately 442 us for 120 previously compiled tools. The final
adapter materializes and freezes that batch once on the Python model
path, validates the exact ordered identities before installing the
derived view, then reuses the nested immutable records after warmup.
A failed or incomplete receipt installs no cache. The native catalog
remains the source of truth; a future native-only model path need not
allocate this compatibility cache. The cache is a memory/CPU trade-off,
not a promise of reduced Python memory on the current model path.
Direct author schemas, callback execution and lexical ranking still
remain compatibility/migration gates. The native catalog is immutable
and stateless with respect to lifecycle transitions; no new Jacquard
machine was introduced.

Release and optimized UBSan exception-disabled catalog drivers passed.
Standalone CTest 22/22 passed. The 681-case initial discovery/schema
and architecture selection passed on each backend; the later larger
catalog-selected selection passed 1,341 with seven optional skips.
Architecture boundary checks passed 21 and strict mypy passed 95
contract source files; root formal inventory passed. The four local
CI batches with native extension/shape/driver support active passed
2,803 (core-a), 2,761 (core-b), 1,809 (bunshin-a) and 1,581 (bunshin-b):
8,954 passed, 101 skipped, zero failures. Additional receipt guards,
cache tests and compatibility refinements were followed by targeted
retests, not a second complete four-batch run: ten catalog-specific
cases, 640 final catalog-selected discovery/schema/scoped cases,
and private real-runtime HTTP/bootstrap selection tests. The minimal
extension passed 54 cases before the final cache refinement; the
final rebuilt and relocated full wheel passed 76 cases using its
packaged Python source and extension. Full TLC and the known
legacy differential sink were not rerun for this stateless change.
The real-provider, optional shell-native, unsupported projection,
formal and legacy sink cases and untracked Rust experiment remain
outside this ordinary regression run.

Matched 120-tool synthetic catalog benchmark with identical Release
native dispatch, same input descriptors and Python lexical policy
on both paths; separate processes, CPU affinity 2-5 and five trials,
warm median per operation:

| Operation | Portable | Native catalog |
| --- | ---: | ---: |
| Visibility filter + exact alias evidence | 9.92 us | 4.18 us |
| Read full contract | 1.12 us | 6.19 us |
| Warm provider schema batch (120) | 10.04 us | 9.11 us |
| Broad exact-alias search | 718.04 us | 774.66 us |
| Domain directory | 72.23 us | 28.78 us |
| Domain purpose search | 106.21 us | 104.24 us |
| Compile entire fixture generation | 12.47 ms | 13.38 ms |

The owner filter and directory benefit from immutable native facts.
The full broad search is still dominated by the compatibility lexical
policy; individual read projection decoding/copying is also slower.
The warm provider batch no longer repeats JSON conversion. Subsequent
work should move the lexical rank relation and model consumption into
the native owner, not multiply conversions. This is not production
latency or PSS evidence. Successive relocated Release .text sizes:
953,960 and 988,648 bytes (+34,688, about 3.64%); I-cache events were not
measured. No live resident or sidecar was installed, restarted or
reconfigured.

## Native discovery ranking

The rank pilot moves all keyword/purpose/intent score and recovery
authority into an immutable typed C++ index. The compiler supplies the
existing tokenization/affirmative-purpose facts, including conditional
word rules and author intent expansions, once. The native relation
preserves exact-alias priority, conservative structured tier admission,
scope, blocked terms, unsupported actions, negation, partial evidence,
purpose BM25, domain narrowing, reciprocal rank fusion and Unicode
code-point spelling recovery. It uses the catalog's selected alias
identities and returns typed score/tier/matched/unmatched receipts.
Python renders selected contracts, directory labels and facets. With
rank enabled no Python lexical vocabulary is retained by the generation.
The tokenizer and author validators remain explicit Python inputs,
not a hidden alternative rank implementation. No state machine was
introduced.

The 111 resident and 36 role catalog declarations yielded 1,187 authored
query cases and 400 deterministic randomized queries. Complete final
search result dictionaries matched the portable path in all 1,587
cases, with additional direct keyword-stage comparisons. Negative
tests poison the Python purpose, conditional vocabulary, partial/fuzzy
and intent policy functions; native-selected retrieval still matches
the expected results. Invalid selected identities and an absent rank
capability explicitly refuse. The exception-disabled Release and UBSan
rank driver passed; CTest 23/23 passed. The larger catalog/rank-selected
runtime suite passed 1,349 with seven optional skips. Four complete
local test batches passed 2,893 / 2,682 / 1,809 / 1,581
(8,965 total, 101 skipped, zero failures). Strict mypy passed 97 source
contracts; architecture checks passed 21. No new TLC topology was
introduced, so the existing model verification remains unchanged.

Matched local 120-tool benchmark, same Release native dispatch on both
paths, separate processes, same authored data and five trials:

| Operation | Portable | Native rank + catalog |
| --- | ---: | ---: |
| Visibility filter | 9.39 us | 4.09 us |
| Read complete contract | 1.11 us | 5.89 us |
| Warm provider batch | 10.31 us | 8.99 us |
| Complete exact-alias search | 707.89 us | 342.90 us |
| Domain directory | 70.52 us | 26.90 us |
| Domain purpose search | 104.11 us | 78.55 us |
| Fixture generation compile | 11.93 ms | 12.97 ms |

The complete broad search now benefits from native ranking, instead of
merely moving schema storage across a boundary. Individual compatibility
JSON reads are still more expensive; future native consumers can avoid
materialization. These are synthetic local timings, not production
PSS, end-to-end throughput or I-cache measurements. No live resident
or sidecar was installed, restarted or reconfigured.
Final relocated full wheel with its packaged Python source and native
extension passed 82 cases, including actual native HTTP bootstrap with
the rank pilot. Successive Release extension .text sections were
988,648 and 1,124,328 bytes (+135,680, 13.72%); I-cache event counts
were not measured.

## FF-owned logical execution state

The logical pilot removes Python ownership of semantic input clocks,
result-owned file grants and inherited/partial line coverage, mutation
snapshots and expiry, turn contexts, and per-request visible result IDs.
Every mutable operation runs on the existing FF ExecutionGate owner via
bounded receipt commands. This is one owner lane, not another scheduler
or C++ mutex. Distinct non-recycled store and restore candidate identity
types are used at the native boundary. Scoped overlays retain their
delegate's store; temporary turns create/retire a separate store on the
same lane. The worker-side file RPC registry was not modified.

The adapter retains only typed legacy-format parsing and value
conversion. The Python LogicalExecutionSessions facade no longer has
a lock or turn-context/visibility dictionaries. Native restoration
validates and prepares a detached complete session/context bundle,
rejects stale or repeated candidate installation, and swaps prepared
maps without allocating in the commit. Any subsequent mutation
invalidates a prior candidate. Visibility is transient, not restored.
The prior portable snapshot format remains readable/writable and the
selected backend is preserved during restore. A late mutation-snapshot
write into a retired lifetime now explicitly refuses on both backends
rather than retaining invisible invalid state. The file capability
facade's reflection-based commit/fallback access was replaced by its
explicit typed owner contract.

Both generated Jacquard topology models and the two guarded TLA+
safety models passed actual TLC using the approved pin. Three negative
variants (late record, wrong candidate and mutation retaining a stale
candidate) each produced the expected counterexample. These are
bounded lifecycle/authority models, not proofs of arbitrary I/O
effects or payload validity. The exception-disabled Release and
optimized UBSan logical and gate drivers passed. All 24 CTest cases
passed. Six native logical tests include 450 deterministic differential
operations, with snapshot equality and visible/digest-specific grant
comparisons after each operation, turn visibility/restore parity,
concurrent owner commands, isolated store retirement and invalid raw
receipt tests. The broad native-selected Execution/File/Bunshin
selection passed 872 with six optional skips. All four complete local
CI batches passed 2,780 / 2,803 / 1,809 / 1,581
(8,973 total, 101 skipped, zero failures). Strict mypy passed 98 files,
architecture boundary checks 21. The relocated full wheel with its
packaged source and native extension passed 51 tests, including actual
HTTP bootstrap selection.

Matched synthetic local benchmark, identical seeded 20 retained
result leases, separate processes on CPUs 2-5, five warmed trials:

| Operation | Portable | Native + FF receipt |
| --- | ---: | ---: |
| Turn context | 0.976 us | 6.574 us |
| Visible result IDs | 0.125 us | 6.860 us |
| 20-result merged file grant | 33.457 us | 14.993 us |
| Full checkpoint bundle | 10.524 us | 40.926 us |

Simple compatibility getters and full checkpoint materialization still
pay crossing/owner receipt overhead. Complex grant reduction benefits
even now; native owner-local Invocation must consume its typed values
directly to eliminate the remaining crossings. These are not production
PSS/CPU or I-cache evidence. Successive relocated Release extension
.text sizes were 1,124,328 and 1,393,448 bytes. No running resident or
sidecar was installed, restarted or reconfigured.

### Lease ownership refinement

The logical store pool now uniquely owns immovable value cells whose
stable value and sole Lease writer share one explicit lineage. Read-only
grant/snapshot/visibility/bundle queries borrow a scoped read access;
mutation and retirement use write access. The FF owner remains
responsible for lifetime and serialization. No Lease or naked alias
escapes the owner callback; direct reference, pointer, reference-wrapper
and borrowed-range results are rejected by constraints. The standalone
driver checks that reference/pointer-returning callbacks are not
callable and that owner cells cannot be moved. This does not claim
proof of arbitrary wrapper internals or of lifetimes outside the owner.

Live native builds now require the existing pinned Lease headers even
without HTTP/history IR; the minimal extension passed 25 logical/gate/
worker cases. Release logical/gate CTests passed with the updated
access path, and the exception-disabled optimized UBSan drivers passed
with Lease checking explicitly enabled. No new state machine or RPC
protocol was introduced.
The selected logical/gate/file/runtime regression after this Lease
refinement passed 301 tests.
