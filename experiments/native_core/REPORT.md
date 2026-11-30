# isolated_demo experiment report

Status of the `pal-native-demo` driver as implemented in this module, and the exact
checks that were actually run. No measurement below is extrapolated, and no scenario
result is reported that was not executed in this worktree.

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

## Not yet observed (explicit gaps)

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

Background handoff, compact, reset, `/btw`, model switch, full maintenance/control,
PluginHost/discovery, proactive work and Bunshin workloads remain on the Python path.
No live settings, credential, service, channel, production runtime root, deployment,
activation or push is touched. Jacquard generated-spec checks are structural, not I/O
proof.

## Completing the experiment

1. Configure the application target with the pinned local source overrides (see
   `README.md`); a missing pin fails configuration by design.
2. Run `differential ordinary` once per wire shape and read
   `report/report.txt`: matching `EvidenceHeader` selection/digest plus equal record
   streams with zero differences is the pass condition; the first differing
   record/field is the defect.
3. Run the remaining differential scripts, then `measure long_history`, and record the
   new numbers with the commands, units, conditions and the named-empty gaps into this
   report. Nothing is to be estimated in the absence of a run.
