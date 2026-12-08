# Native resident migration verification

Development implementation: `ff9f5243ecdcf03f1807fda52f132065ea37a102`
(`experiment/native-core-slices`), Release Linux x86-64 / CPython 3.13.
This report is a development/private-runtime verification record, not a
claim that a running Pal process has loaded the new core.

## Ownership and activation boundary

- The native resident owns turn orchestration, admission, timers, typed
  receipts, exact cancellation and joined shutdown through FF/libuv.
- Execution has default-selected native route/registry/catalog/rank,
  lifecycle/worker, result/output, logical and snapshot owners.
- The native history table and cut/run owners are authoritative. An exact
  settled record token supplies an immutable batch and detached route
  facts. Warm projection takes a read Lease; only a miss needs write
  authority and token revalidation. A prepared stream owns its exact L
  wire chunks independently of replacement; R is encoded separately.
- The model host, IR library, registry and all four shape images in the
  payload-enabled wheel use the exception-disabled ABI. Images share the
  same typed model-service contract. The Python Portal binding uses an
  owning DTO boundary to the independent native model host library.
- The generic HTTP/WebSocket services select the native owner by default.
  Their current Python facade uses typed request/action and observation
  values, with raw bytes rather than hex/JSON data serialization.
- The new encrypted mmap v2 journal is selected for new or existing v2
  roots. A legacy-only root is never silently imported. The asynchronous
  native storage owner records only changed native history values and
  exact revision/reference metadata after the acknowledged commit.
- Sidecar RPC contracts and extension implementations are unchanged.
  No live activation, service restart, or runtime configuration migration
  was performed.

The native owner cutover is distinct from eliminating the whole Python
application. Provider/model-specific hooks, explicit cache wire policies,
continuation/auth profiles and unsupported request features select the
compatibility strategy *before* native shape operation admission. In
particular, the configured DeepSeek normalizer is not claimed to run in a
native shape image; it uses the generic native transport where admitted.
No native refusal is retried through a different codec. Python remains
the bootstrap, extension/Facade and rollback boundary. The facade still
collects full history views for prompt contributors, visibility policies
and diagnostics; the measured R-only wire/budget hot path is native, but
this does not mean every Python history read is eliminated. CPython
conversion errors, third-party/STL allocation failure audit and incomplete
libcurl WebSocket refusal bodies are explicit remaining boundary issues.

## Verification

| Check | Result |
|---|---|
| core-a | 3061 passed, 1 skipped |
| core-b | 2586 passed, 12 skipped |
| bunshin-a | 1831 passed, 44 skipped |
| bunshin-b | 1614 passed, 52 skipped |
| Total | **9092 passed, 109 skipped, 0 failed** |
| Actual no-exception live Release CTest | 35/35 |
| Exception-disabled standalone build with Lease checking | 29/29 |
| Native formal checkers | 19 scripts, 285/285 outcomes: 88 safety runs and 197 required mutant counterexamples |
| Independent resident verifier | all stages, including ASan/UBSan and TSan |
| Domain contracts | mypy, 102 source files; architecture and dynamic access regressions included above |
| Root TLC inventory | passed (inventory only, distinct from the actual native TLC runs) |

The 109 skips include platform/environment or explicitly optional test
profiles; none is counted as a passing assertion. Formal evidence covers
the generated relation and its stated bounded invariants/guards. It is
not a proof of arbitrary C++ runtime payloads, OS callbacks or allocation
behavior.

The full wheel was built from the implementation commit and installed
outside the checkout. It includes the CPython extension, IR library,
model-host library and four adjacent shape images with relative RPATH.
`MODEL_NOEXCEPT_ENABLED=1` was verified; a regular exception-enabled shape
image is refused before binding. The installed IR, model-host and four
shape images have no direct imports of C++ throw/catch dispatch or the
exception personality routine. Standard library allocation failure is
not thereby proved recoverable.

Actual private cross-process restore/write/restore passed both sequences:

- Python → native → Python, three settled turns, legacy format retained.
- Native → Python → native, three settled turns, v2 mapped format retained.

The second sequence exposed a real regression: the Python authoring
boundary emitted a `L1MessageKind` StrEnum rather than a primitive string.
It could read/rebase v2 but refused new writes. That field is now
canonical at IR construction; the strict persistence validator was not
weakened. The final regressions exercise a new portable write after native
restore.

Other lifecycle findings included accepted-but-not-armed timers at
shutdown, and a recycled pthread ID making a post-join destructor
misidentify its thread. Both are Pal lifetime protocol defects, not
evidence of defects in FF, Lease, Portal or Jacquard.

## Resident performance (single measurement run)

Same installed wheel, independent private Python/native processes,
warmup before sampling, same local workload and identical settled L1
content. Linux process PSS is the resident alone (not sidecars/client).
No real provider calls. The whole-process comparison uses each backend's
default persistence profile (legacy in fresh Python roots, mapped v2 in
fresh native roots).

| Workload | Metric | Python | Native | Native change |
|---|---|---:|---:|---:|
| 40 loopback SSE turns | CPU seconds | 4.16 | 2.37 | -43.0% |
| | p50 ms | 106.85 | 92.29 | -13.6% |
| | p95 ms | 175.22 | 101.71 | -42.0% |
| | settled PSS MiB | 192.64 | 169.96 | -11.8% |
| 25 stub turns | CPU seconds | 1.55 | 1.85 | +19.4% |
| | p50 ms | 68.25 | 104.61 | +53.3% |
| | p95 ms | 100.75 | 137.28 | +36.3% |
| | settled PSS MiB | 154.82 | 161.23 | +4.1% |

The pure stub has no real codec/SDK workload to save, and fixed native
ownership/FF crossings and storage costs remain visible. Do not claim
universal latency or memory gains. These results are local loopback
measurements, not live DeepSeek/OpenAI/Anthropic provider benchmarks.

### Frozen L wire admission

Five alternating cold/full versus warm/split admissions per shape,
~1.636 MB identical request bytes, real model/FF/Portal driver;
the loopback comparison verifies *byte-identical* wire bodies.

| Shape | Cold CPU ms | Warm CPU ms | Warm newly sealed bytes | Reused fraction |
|---|---:|---:|---:|---:|
| Gemini Interactions | 4.698 | 0.064 | 592 | 99.964% |
| OpenAI Completion | 4.372 | 0.066 | 570 | 99.965% |
| OpenAI Responses | 4.393 | 0.085 | 628 | 99.962% |
| Anthropic Messages | 4.781 | 0.075 | 524 | 99.968% |

This is Prepare/admission CPU, not whole-turn or provider latency. The
cold/warm ratio is 51.7–73.4x. The immutable L chunk manifest is reused;
no network bytes are incorrectly omitted.

### Checkpoint scale

Eight draft-change measurements per configuration. At 256 settled
10-KiB turns, the native revision async v2 median was 10.778 ms versus
20.427 ms for portable v2 (same 424-byte committed delta). At 32 turns,
native revision async was 9.884 ms versus portable v2 11.795 ms.
The legacy route was faster in this local fsync workload
(5.888 / 4.796 ms for 256 / 32); v2 has different durable-record and
fencing guarantees. This is not a claim that mmap makes every write
faster.

### Instruction footprint

Release exception-enabled comparison image .text bytes versus the actual
installed exception-disabled image:

| Shape | Regular | No exceptions |
|---|---:|---:|
| Completion | 283278 | 244392 |
| Messages | 311150 | 267090 |
| Responses | 384654 | 331029 |
| Interactions | 340782 | 282642 |

This is binary instruction footprint, not an I-cache miss measurement.
Hardware performance counters were not available for this run.

## Reproduction

Run the four CI batches with the built native driver paths and private
disk-backed HOME/TMPDIR, and the native `spec/check_*.py` checkers against
the pinned Jacquard source and approved TLC jar. Use
`live/benchmark_runtime.py --workload sse --messages 40`,
`live/benchmark_runtime.py --workload stub --messages 25`,
`model/benchmark_projection.py <native-build> --pairs 5`, and
`persistence/benchmark_history_delta.py --turns 32 256 --repeats 8`.
The installed-package roundtrip tool supports `--first-native` for the
mapped rollback direction. No existing runtime root is needed.


## Follow-up: frozen surface, prompt epochs and owning mailbox

The frozen surface/prompt epoch snapshot is `22872051`; the owning
resident mailbox snapshot is `1e0275ab`. These are additional
development-worktree checks, not replacements for the historical installed
wheel measurements above.

| Check | Result |
|---|---|
| Frozen surface/prompt and visibility stage, four CI batches | 9,116 passed, 109 skipped |
| Owning mailbox stage, core-a (rerun after removing dynamic ABI probing) | 2,978 passed, 1 skipped |
| Owning mailbox stage, core-b | 2,715 passed, 12 skipped |
| Owning mailbox stage, bunshin-a | 1,831 passed, 44 skipped |
| Owning mailbox stage, bunshin-b | 1,614 passed, 52 skipped |
| Subsequently added UTF-8, malformed terminal and typed/legacy observable-parity tests | 3 passed (25-test focused file) |
| Actual native CTest suite | 39/39 |
| Relevant owner-loop focused suite | 63 passed |
| Architecture and new receipt tests after declaration-table correction | 46 passed |
| Domain mypy | 102 source files, no issues |

The actual Jacquard/TLC history-round, turn-publication and turn-program
checkers regenerated/compared their relations, passed their declared
baseline models and detected all expected mutations (18 checks across the
three checker runs). The mailbox representation does not change the
generated turn topology. Payload/domain conditions are tested directly;
they are not claims made by the TLA+ model.

Three consecutive incremental extension builds including the large Portal
binding translation unit completed in approximately 40.4 seconds each on
the Ryzen 5 7640HS workstation. This is measured by build log creation and
completion timestamps, not a controlled previous-workstation comparison.

The same private 40-turn loopback SSE workload, now running against the
current source and compiled extension, reproduced identical settled L1
content on the Python and native paths:

| Metric | Python | Native |
|---|---:|---:|
| Resident CPU seconds | 4.36 | 2.47 |
| Settled resident PSS MiB | 192.09 | 174.27 |
| Response median ms | 111.75 | 92.43 |
| Response p95 ms | 182.28 | 112.52 |

This is one paired run of the complete system, not an isolated effect
mailbox microbenchmark. The previous native run was slightly faster in
some metrics; the new representation must not be described as a measured
incremental speedup from that earlier snapshot. Plugin owners, some full
history materialization paths and explicit compatibility-provider policies
remain. The live user runtime was not restarted or modified.

The native wheel was also built from an exact archive of `1e0275ab` with
the pinned local dependencies and all four shape images. The private
installed-wheel import declared all three owning mailbox ABI capabilities.
Both installed-package rollback/recovery directions passed:
Python → native → Python on a legacy root and native → Python → native on
a mapped root, each retaining three exact settled turns. No live root or
installed user interpreter was changed.

## Follow-up: compiled Responses SSE envelope (scalar)

Development code snapshot `8c5ed84f` is the first shape-specific lexical
schema pilot. It changes the native Responses SSE envelope, not the
non-stream body parser or the request serializer. Shared IR syntax scanning
is still scalar. The finite name tables and required field rules are
generated at compile time; semantic phase topology remains Jacquard-owned.

The exception-disabled shape driver admits/rejects escaped keys, arbitrary
field order, UTF-8 and surrogate values, duplicate and nested duplicate
keys, unknown event tags, missing/wrong-typed required fields, numeric overflow, raw NUL,
depth limits and retained replay payloads. The four shape images and
standalone drivers were rebuilt with the shared scanner. CTest: 39/39.
The existing full model-registry/shape checker completed all 115 baseline
and expected-mutant TLC checks, including the exact Responses item relation.
Domain mypy: 102 files, no issues.

The isolated release driver compares three representative delta envelopes
(output text, reasoning summary, function arguments), 150,000 events per
side. Across five alternating samples, its same-build DOM median was
203.276 ms and compiled envelope median 158.879 ms (21.8% less wall time).
Both produce the same observable checksum. A second isolated paired
measurement uses the previous installed shared IR library versus the new
shared IR and typed sink, 300,000 events per side: median process CPU
403.302 ms versus 333.014 ms (17.4% less), five alternating samples with
equal checksums. These are parser-level observations, not a measured
whole-turn speedup. The old and new generic DOM CPU measurements overlap
(three alternating samples: median 411.275 / 419.852 ms); there is no
controlled claim of generic parser improvement.

Exact installed release image sizes, in bytes:

| Image/section | Previous | Scalar compiled envelope |
|---|---:|---:|
| Responses .text | 331029 | 339253 |
| Responses .rodata | 28816 | 43408 |
| Common IR .text | 141106 | 143314 |
| Common IR .rodata | 10000 | 10096 |

The shared scanner avoids duplicating lexical code inside the shape
image; its DFA tables still have a data-footprint cost. No hardware I-cache
or SIMD measurements are claimed. The wheel built from exact snapshot
`8c5ed84f` includes the new common scanner and four provider images.
Private installation, 28 Responses loopback item/tool cases, and both
Python/native recovery directions on legacy and mapped roots passed.
The active user instance was not touched.

The full Python matrix recorded 2,978/1 (core-a), 2,718/12 (core-b),
1,831/44 (bunshin-a), and 1,614/52 (bunshin-b) passed/skipped, respectively:
9,141 passed, 109 skipped. One initial reference-restart failure exposed a
preexisting marker/signal-handler publication race; the isolated reference
fixture was corrected in `efd994c2`, the failing batch reran successfully,
and seven focused reference tests passed, including the additional immediate-
signal regression. No resident production lifecycle was changed by that fix.

## Follow-up: batched SIMD scanner and common JSON promotion

`138ef078` admits a bounded, provider-neutral JSON grammar with explicit
direct scalar, scalar-batch, AVX2 and AVX-512BW cursor policies. Each batch
is compressed into two 64-bit masks; no intermediate document-wide token
tape is allocated. Vector instructions are isolated in target-attributed
classifiers and selected before parsing. The reference SAX token producer
is still explicit. The automatic Responses path uses the available vector
mode on full batches and direct scalar for inputs shorter than 64 bytes or
without supported SIMD. AVX2 and masked AVX-512 tails stay within the view.

Five rotated CPU-time samples on the Ryzen 5 7640HS, with equal result
checksums for each workload (150,000 representative small delta envelopes,
12,000 4-KiB delta envelopes containing plain, escaped and Unicode text):

| Scanner mode | Small frames median ms | 4-KiB frames median ms |
|---|---:|---:|
| Previous reference SAX | 160.615 | 251.697 |
| New direct scalar grammar | 49.954 | 37.962 |
| Scalar 64-byte batches | 63.447 | 57.314 |
| AVX2 batches | 47.506 | 9.965 |
| AVX-512BW batches | 46.562 | 9.151 |
| Actual automatic selection | 47.018 | 9.136 |

The complete scanner change is 3.4x and 27.5x faster on these parser
workloads. The additional SIMD benefit over the **new direct scalar**
grammar is approximately 6% and 76% less CPU, respectively; comparing
identical batched cursor policies isolates the vector classification cost.
These are not whole-turn/model latency measurements.

In the release build the common IR .text grew from 143314 to 192693 bytes
and .rodata from 10096 to 12248, while the Responses image .text changed
339253 → 339221 and .rodata stayed 43408. A temporary classifier-erased
single compiled grammar reduced the test executable's .text by about 31.1
KiB and kept SIMD near equal, but slowed its direct scalar path on this
machine; the specialized grammar instances were retained. No I-cache
counter improvement is claimed.

`ecb2e1bf` promotes the same scanner to the existing canonical
`ir::parse_json` DOM sink, including all four shape codecs and open IR
extension/argument paths. The reference parser remains explicitly callable;
it is never retried after an automatic scanner error. No DOM layout,
semantic guard or generated lifecycle topology changes. The standalone
comparison of an Anthropic-style nested envelope (same counts as above)
measured reference/automatic median CPU of 172.693/89.036 ms on small
frames and 242.353/11.794 ms on 4-KiB frames, with identical checksums.
Other shape-specific typed envelope compilers remain subsequent work.

Direct differential tests cover token traces, typed envelopes and canonical
DOM values/serialized order over generated Unicode/escaped and mutated
inputs, numeric ranges, all 256 byte values at each 64-byte offset and
protected page boundaries. Both the SIMD pilot and canonical promotion
passed exception-disabled ASan/UBSan drivers. The prior formal model
checker again completed all 115 baseline and expected-mutant checks;
no runtime lifecycle relation was changed by the lexer.


The portable-only classifier branch was also compiled and run with the
x86 vector path excluded in a temporary driver build (not an ARM hardware
test). The exact `138ef078` wheel passed 28 Responses item/tool loopbacks.
The exact `ecb2e1bf` wheel passed 178 provider/host/auxiliary loopback
tests (8 skipped by existing capability/shape conditions), and both
legacy-root and mapped-root private rollback/recovery sequences retained
three settled turns. The prior full SIMD pilot matrix passed 9,142 tests
with 109 skips. CTest on the promoted native build passed 39/39.

A supplementary CJK-heavy test (12,000 events, approximately 4 KiB decoded
text, five rotated samples) measured reference/direct-scalar/automatic CPU
of 228.924/43.018/47.969 ms with raw UTF-8 and
310.904/126.023/139.401 ms with ASCII Unicode escapes. The new grammar
still substantially improves both, but the batched automatic mode is
slightly slower than direct scalar on these deliberately dense special-byte
workloads. The large ASCII-span speedup is not a universal Unicode speedup.

The final promoted development build's full matrix also passed:
core-a 2,978/1, core-b 2,718/12, bunshin-a 1,832/44 and bunshin-b
1,614/52 (passed/skipped), totaling 9,142 passed, 109 skipped,
zero failures. The deployed user runtime was not modified.

## Resident settled-L selection

Implementation `3c8d8972` (exact source-archive wheel; the subsequent
`c0e701b7` and `78b9e171` commits add regression assertions only).
Ordinary admitted native-direct prompt assembly now uses the L1 owner's
closed selection receipt, exact projection pins and detached facts. Active
round mutation preserves warm receipts; closed mutation and full
replacement invalidate them. Raw pin reads are independent of the table
owner's lifetime and keep owner-thread affinity. Native refusal for
unsupported semantic transforms chooses compatibility before native
operation preparation. An exact old pin survives replacement/reset.

The real two-turn HTTP/SSE default-profile regression checks both user
messages and the previous assistant reply on the second wire request,
absence of the Python wire encoder, no selected raw materialization during
native generation, and zero ordinary settled record reads from
`build_turn_prompt`. The DeepSeek compatibility profile continues to
select its Python extension strategy before generation. Targeted native
table tests cover warm/active mutation, duplicate identity, replacement,
reset, detached pin lifetime, foreign-owner refusal, indexed evidence and
unsupported projection.

On the Ryzen 5 7640HS, the isolated `history/benchmark_selection.py`
workload (256 closed turns, 8 messages each, 1 KiB text, 100 warm samples)
compares the prior compatibility selection path (retained Python source
views, visibility projection and native batch receipts) with native selected
receipts. It measures neither whole-turn latency nor every remaining Python
boundary.

| Selection component | Compatibility | Native selected |
|---|---:|---:|
| Cold selection | 37.859 ms | 2.935 ms |
| Warm selection median | 8.308 ms | 0.591 µs |
| Additional PSS at selection | 6,700 KiB | 3,996 KiB |

The installed wheel resident extension's `.text` changed from 2,315,896
to 2,334,776 bytes; `.rodata` changed from 57,576 to 58,024 bytes.
Instruction footprint grew modestly; no I-cache gain is inferred.
The warm measurement is specifically receipt selection, not the later
context/identity or wire processing. The Python R capture and cut payload
proof still need migration, and cold selection still exports detached
metadata for closed records.

Native Release CTest passed 39/39, the exception-disabled table driver
passed ASan/UBSan and Lease-checked UBSan, and mypy checked the 102 contract
files. Actual TLC runs for streaming round, turn publication, cut and compact
run checked the generated relations with 19/19 outcomes (9 safety runs,
10 expected mutant counterexamples); the publication topology is unchanged.
The exact installed private wheel passed 23 table/HTTP differential tests
(23 deselected by the focused filter) and both legacy-root and mapped-root
native/portable rollback sequences preserved all three settled turns.

The final implementation's four-batch regression passed core-a 2,981/1,
core-b 2,718/12, bunshin-a 1,832/44 and bunshin-b 1,614/52
(passed/skipped): **9,145 passed, 109 skipped, zero failures**. The
subsequently added unsupported-projection assertion also passed against the
development build and the exact installed wheel, bringing the independently
verified unique test count to 9,146. The strengthened settled-read assertion
was separately rerun on both default profiles and included in the installed
wheel loopback run. Formal inventory and compact formatting checks passed.
No user runtime activation, configuration change or resident restart.

## Native R submission proof and cut planning

Implementation `4937a31a`. The closed-prefix candidate receipt exports
only relevant physical suffix IDs and the table epoch, never L/R message
payloads. The native proof pins immutable batch ranges and an optional
selected draft, exact table/fence/target, and accepted-ID obligations.
The owner checks equality of an unchanged or replaced semantic prefix
without Python IR (including every native content alternative, replay,
metadata, result effect and snapshot reference). The derived protocol
index is built in the canonical record validation pass, not by rescanning
frozen history during a request. Explicit promotion planning consumes the
same index. Publication stays on the existing generated cut transaction.

The differential test compares all 32 transport-ID subsets across active,
settled and interrupted histories (96 cases), including empty leading
records, authored context, paired tool calls, incomplete responses and
promotable positions before and after admission. Other tests exercise a
late R append that must not invalidate an unchanged proof, modified
captured payload, numeric/object-order equality, old proof lifetime,
foreign owners, forged target/required IDs and cut fence, stale candidate
epoch and native streaming advance. The real default two-turn HTTP/SSE
regression verifies that both accepted submissions move their exact cut,
with zero Python record reads and zero lazy proof materialization for the
native and the explicitly selected compatibility-model profile.

The isolated `history/benchmark_submission.py` workload retains warm
portable Python views atop the same native L1/cut owners. It measures
capture plus validation (not cut publication or whole-turn latency), while
passing the full request identity manifest and selecting just four R
messages. 200 rotated samples on the Ryzen 5 7640HS:

| Workload (256 settled turns, each 8 messages) | Previous proof median | Native proof median |
|---|---:|---:|
| Active turn 512 messages; 2,560 request IDs | 147.416 µs | 56.940 µs |
| Active turn 16 messages; 2,064 request IDs | 74.667 µs | 47.076 µs |

An initial full-ID native conversion was slower; the final R-only
candidate/acceptance boundary removes that overhead. Remaining Python
identity manifest and membership sets still have a cost, and model-host
R JSON handoff and active prompt-context authoring are separate next
migration targets. The native proof is not a claim of an entirely
Python-free request path.

Actual Release CTest 39/39, exception-disabled ASan/UBSan and Lease-checked
UBSan driver passed. The actual generated round/publication/cut/compact
relations were checked by TLC (19/19 outcomes: 9 safety, 10 required mutant
counterexamples). These check lifecycle topology, not every runtime
payload guard; the differential/driver tests cover those obligations.
Mypy checked 102 contract files; formal inventory and formatting passed.

The later test-only commit `3937ae26` adds a deterministic differential
sweep of 1,000 randomized physical histories and 4,000 consecutive
submission captures/validations, including mixed active/closed records,
incomplete messages, empty turns, tool order and partial cuts. All agreed
with the portable owner. The exact `4937a31a` source-archive wheel passed
29 installed table/HTTP tests with the final test assertions (23
deselected by the focused filter); both legacy-root and mapped-root
native/portable restore sequences retained all three settled turns.

The installed resident extension's `.text` grew from 2,334,776 to
2,376,120 bytes and `.rodata` from 58,024 to 58,568 bytes. No instruction
cache reduction is inferred from source layout or the proof speedup.

The final implementation's four-batch regression passed core-a 2,986/1,
core-b 2,718/12, bunshin-a 1,832/44 and bunshin-b 1,614/52
(passed/skipped): **9,150 passed, 109 skipped, zero failures**. The
subsequent generated-history regression ran separately against the
development and exact installed wheel, for 9,151 independently verified
unique tests. No user runtime activation, restart or configuration change.

## Native active R projection and model/budget pins

Business implementation `ec1a3480`; subsequent test-only commits
`7a28f13c` and `b4abaeb1` add active-pin replacement, artifact refusal
and native usage-boundary assertions. The active L1 owner applies native
visibility, region assignment and the shared admitted wire metadata policy,
then issues its exact immutable active batch and detached raw compatibility
pin. Warm record receipts take a read Lease. Ordinary direct budget and
generation consume this pin; the JSON envelope contains only externally
authored suffix messages. The native request decoder reuses the exact
batch with an empty suffix, reserves once for a combined native vector
otherwise, and refuses an unresolved artifact. The budget book keeps the
pin as a separate fact segment and invalidates facts on exact replacement.
The model shape ABI and existing lifecycle relations are unchanged; the
host and Portal extension are built together.

In the real default two-turn native HTTP/SSE case, all six budget calls
carried the typed R pin, both generation calls carried it, the user
messages and prior reply were present on the actual wire, and there were
zero active projection compatibility materializations. The existing
Python wire and budget differential tests compare the full effective
request and usage-boundary behavior. Explicit DeepSeek compatibility
still uses its selected policy before preparation. Direct native driver
and Python tests verify old pin lifetime, cache reuse, changed same-ID
content, typed suffix ordering and unresolved artifact refusal.

The isolated `history/benchmark_right_projection.py` uses the same native
host on both routes, with an already-constructed Python active view in
the old route. 90 rotated samples per workload, 1 KiB text per active
message and one small dynamic authored suffix, on Ryzen 5 7640HS:

| Component | 512 messages: compatibility → native | 16 messages: compatibility → native |
|---|---:|---:|
| Warm request envelope construction | 2,035.686 → 26.929 µs | 73.254 → 9.347 µs |
| Warm native budget receipt | 7,205.219 → 51.194 µs | 254.898 → 26.954 µs |
| First budget receipt | 8,821.772 → 4,351.586 µs | 491.873 → 507.141 µs |
| Native cold active pin preparation | 139.706 µs | 29.925 µs |

These are local component measurements, not whole-turn performance or
process-memory claims. The old source is already warm. A new active record
revision still prepares its projected batch; native append/response writes
and incremental per-span reuse remain open. A dynamic authored suffix
requires one native joined vector for generation; the budget does not
flatten it. Request policy/tool headers are still the external canonical
envelope. The active Python prompt-context authoring and raw L1 reads needed
by those effects are not claimed removed.

The exact installed wheel passed 61 focused table/HTTP/IR tests (23
deselected); both legacy-root and mapped-root native/portable recovery
sequences retained all three settled turns. Release CTest 39/39 and
exception-disabled ASan/UBSan table, pinned-request decoder and native
budget driver passed. Actual TLC checkers for model registry/host/shape
relations and history round/publication completed 123/123 outcomes
(33 safety checks, 90 required mutant counterexamples); formal inventory
and the 102 mypy contract files passed. The installed resident extension's
`.text` changed from 2,376,120 to 2,390,648 bytes, and native model host
`.text` from 445,352 to 449,448. No I-cache gain is inferred.

The next bottleneck is the existing IR write boundary. A separate baseline
using preconstructed cumulative assistant snapshots, each adding 64 bytes
to one in-progress message, measured median of three runs:
256 updates/16 KiB final text, Python table 0.11 ms versus current native
compatibility writer 7.60 ms; 1,024 updates/64 KiB, 0.44 versus 78.85 ms.
This deliberately isolates the already-materialized update transfers,
not provider or user-visible latency. Reprocessing a growing JSON
snapshot per delta is explicit migration debt; the next native write
contract must consume incremental typed deltas instead.

The four-batch regression passed core-a 2,988/1, core-b 2,718/12,
bunshin-a 1,833/44 and bunshin-b 1,614/52 (passed/skipped):
**9,153 passed, 109 skipped, zero failures**. The strengthened active
replacement/invalid-artifact and native budget-driver assertions were
separately rerun on the exact business build and installed focused
wheel. The user runtime, sidecar contracts and decorated tool Facade
were not changed or activated. This is one verified frontier of the
larger resident-native goal, not completion of that goal.

## Typed assistant delta, preview and accepted-response writes

Business revision `26d09ea0` (including the portable acceptance-hook
regression fix) seals the response and incremental observations in the
native model owner. The shape module ABI and generated lifecycle relations
are unchanged. The default two-turn real SSE runtime test verifies both
accepted assistant messages enter the native round through the exact
response pin; the usage boundary receives the same pin and neither
assistant is reserialized by the Python compatibility writer. Four
ordinary preview updates carry native parts without materializing them on
the hot path. After shutdown their immutable snapshots remain readable;
replaying their typed deltas into a separate native L1 table matches the
portable store at every step, including revisions and timestamps. A
transformed Python message loses the original write proof. The four
shape-specific real SSE regressions also compare coalesced text, reasoning,
tool calls, item commitments and detached preview lifetime.

The C++ no-exception driver checks sequential and stale delta guards,
duplicate call/item rejection, UTF-8 and finite structured values, foreign
owner refusal, terminal replacement, historical snapshot immutability and
65,536 leaves in a single balanced preview segment. The existing Jacquard
round and turn-publication transitions retain their exact guards; the host
pull completion still joins the same generated stream phase.

Local isolated append benchmark, median of three release runs (in
milliseconds; one repeated sealed 64-byte delta, preconstructed legacy
JSON snapshots; both final visible records are identical):

| Updates / final text | Typed native owner append | Cumulative native JSON |
|---|---:|---:|
| 256 / 16 KiB | 0.0161 | 0.9004 |
| 1,024 / 64 KiB | 0.0439 | 9.0516 |

A separate installed-wheel measurement includes the Python
`L1TurnStore` and Portal adapters (median of five, preconstructed
observations/snapshots, equivalent final text):

| Updates | Typed native path | Cumulative native JSON path | Portable prebuilt snapshots |
|---|---:|---:|---:|
| 256 | 0.1699 | 7.9032 | 0.1423 |
| 1,024 | 0.6746 | 83.2197 | 0.4914 |

The typed Portal path is about 47x/123x faster than the former native JSON
compatibility path for those particular samples, but it still has
boundary cost relative to portable prebuilt snapshots. Neither benchmark
includes provider transport, preview-tree construction, scheduling,
channel effects, nor complete-turn or RSS performance. The default
deferred runtime does not publish each preview into L1 in either design.
The installed extension's `.text` is 2,422,840 bytes (previously
2,390,648); model host `.text` is 459,688 (previously 449,448).
No I-cache improvement is inferred.

Release CTest 39/39, ASan/UBSan exception-disabled L1/preview driver,
33 actual TLC safety checks and 90 required mutant counterexamples
(123/123), generated relation checks, formal inventory and 102 mypy
contract files passed. The installed exact business wheel passed 77
focused tests (36 deselected), including the four shape SSE tests and
portable acceptance regression; legacy-root and mapped-root cross-backend
restart sequences each retained three settled turns. All runtime roots,
HTTP endpoints and installations were private, and the user's live
runtime and Sidecars were not activated or modified.

All four regression batches completed with **9,153 passed, 109 skipped**
(core-a 2,988/1, core-b 2,718/12, bunshin-a 1,833/44,
bunshin-b 1,614/52), plus the four new real-shape preview tests run
separately. The first core-a run found a portable acceptance-hook
argument regression; the restored call contract passed its full
core-a rerun and exact-wheel regression. The remaining batches passed
their original runs. No failures remain in the recorded checks.

## Native tool-result publication, rollback and snapshot handoff

Business revision `ade6aa1f`; real runtime regression `6803c210`.
The native table receives only the newly authored tool-result part. It
prepares the new visible record and success ledger through the existing
Jacquard publication/round retirement contract, and optionally retains an
immutable predecessor in an owner-issued rollback pin. The recorded
successor token, original table, turn and call bind restoration. Repeated,
foreign and intervening-write proofs refuse; validation rejection or
reentrant mutation leaves the candidate unpublished.

A separate canonical reference pin flows through Portal into the
FF-owned snapshot ledger. Canonical path and symlink checks run on that
owner before history publication, and the existing typed successor
transfer/conservative failure behavior follows publication. No Python
reference materialization, whole L1 read or whole-turn JSON replacement is
used for the ordinary native route. The portable snapshot reader and
explicitly noncanonical legacy reference metadata remain covered by
differential regressions.

The real default-profile SSE tool round executes a decorated indirect
tool, spills a 100,000-character tool output, publishes the tool result via
the native table and sends the correctly bound result in the next model
request. The test disables full L1 compatibility reads, whole-record
preparation and native reference materialization inside result publication.
The cross-module failure test exercises the actual TurnExecutor: a
dependent delivery refusal restores the predecessor and removes the
uncommitted reference, then a successful retry transfers ownership.
Additional direct/native-versus-portable tests check full result fields,
callbacks, stale/foreign rollback, revision and conversation timestamps,
success-hint index, predecessor reference retention, substituted symlink
refusal and legacy metadata compatibility.

Installed-wheel history append benchmark, median of seven, milliseconds
(one new tool result and pre-existing native active record; the compatible
Python view is already warm for the old path):

| Active prefix | Native result path | Old native whole-turn compatibility | Portable warm record |
|---|---:|---:|---:|
| 32 x 1 KiB | 0.0524 | 0.4763 | 0.0412 |
| 256 x 1 KiB | 0.1293 | 3.7447 | 0.1178 |

Both result records have equivalent protocol, metadata and content. This
isolates publication/Portal conversion; it excludes model transport,
tool execution, snapshot IO and whole-turn latency. The native path still
reserves and copies the visible active batch locally; the remaining
segmented-prefix allocation optimization is not claimed complete.
The installed extension `.text` is 2,457,912 bytes (previously
2,422,840); model host `.text` remains 459,688. No RSS/I-cache
improvement is inferred.

Release CTest 39/39; exception-disabled ASan/UBSan L1 table and snapshot
ledger drivers passed. Actual TLC history round, turn publication and
snapshot ledger checks completed 24/24 outcomes (8 safety and 16 required
mutant counterexamples). Formal inventory, generated relation checks and
102 mypy contract files passed. The installed exact business wheel passed
54 focused tests (23 deselected), including the real native tool round.
Both private alternating native/portable restart sequences retained all
three settled turns. An additional private conformance run selected native
payload ownership for existing L1/Execution/result-snapshot regressions:
82 passed. No live Pal process, Sidecar or user runtime configuration was
modified or activated.
The non-IR/non-HTTP minimal live extension also compiled and declared
the new history mutation capability disabled (no reference-pin reader).

The four-batch regression completed **9,162 passed, 109 skipped, no
failures** (core-a 2,990/1, core-b 2,721/12, bunshin-a 1,833/44,
bunshin-b 1,618/52), with the new real-tool HTTP round separately passed
on both the development build and the installed business wheel.

## Native user/context publication and exact active record facts

Business revision `70331cdf`. New user messages, closed-batch tool context
and Prompt Context changes enter the native history owner as typed
operations; only newly authored messages cross the compatibility boundary.
The native owner checks identity, expected revision, role, pending calls
and context coverage, then uses the existing Jacquard publication
contract. Identical replays do not increment the revision or fire
publication hooks. Reference-pin transfer now resolves the turn identity
on its native owner instead of reading a Python turn payload.

An exact active-record view publishes metadata, message identities,
role and visibility facts, targeted evidence positions and the immutable
raw selection pin. Ordinary native prompt assembly uses these facts and
the existing native active projection; whole Python L1 materialization is
an explicit compatibility read, including the cold legacy preamble
migration. The actual two-turn default SSE regression instruments
these boundaries. The unchanged Python Prompt Context planner remains
the reference for digest, source/event ordering, checklist rendering
and policy; it consumes targeted native evidence rather than rebuilding
all active messages. This is not yet a native implementation of that
planner. Publication also still copies the active vector locally; it
does not yet use segmented persistent prefix storage.

Differential tests cover user and context revisions, duplicate identity
and no-op handling, expected-revision conflict, pending-call refusal,
coverage, old immutable selection pins, targeted checklist evidence,
context replacement/withdrawal and reference ownership. Portable and
native retained records and model-visible outputs agree.

Installed-wheel component benchmark, median of seven, milliseconds
(each prefix message contains 1 KiB; full active payload and active
facts are cold reads):

| Active prefix | Full active payload | Exact active facts | Native context append | Whole-turn compatibility append | Previous context plan update | Current context plan update |
|---|---:|---:|---:|---:|---:|---:|
| 32 | 0.3406 | 0.0217 | 0.0512 | 0.8048 | 0.9517 | 0.2970 |
| 256 | 2.6391 | 0.1153 | 0.1637 | 6.1278 | 6.0609 | 0.5476 |
| 1,024 | 11.7361 | 0.3972 | 0.6024 | 25.8574 | 25.7746 | 1.4540 |

The previous planner measurements use the preceding installed business
wheel. These samples isolate history publication and a context-planning
update, not model transport, entire turn latency or RSS. The installed
extension's `.text` is 2,483,704 bytes (previously 2,457,912); model host
`.text` remains 459,688. No I-cache improvement is inferred.

Release CTest 39/39, ASan/UBSan exception-disabled L1 driver, 24 actual
TLC outcomes (8 safety and 16 required mutant counterexamples across
history-round, turn-publication and snapshot-ledger models), formal
inventory, generated-relation checks and 102 mypy contract files passed.
The installed exact business wheel passed 100 focused tests (23
deselected), including the real two-turn native SSE assembly audit
and tool-result spill round. Independent, private portable/native/portable
and native/portable/native restart sequences each retained three settled
turns. No live Pal process, Sidecar or user runtime configuration was
modified or activated.

The four-batch regression completed **9,167 passed, 109 skipped, no
remaining failures** (core-a 2,993/1, core-b 2,723/12, bunshin-a 1,833/44,
bunshin-b 1,618/52). The first core-a run found an unreviewed dynamic
module-capability access; the typed compatibility capability check
passed the complete core-a rerun and exact installed-wheel architecture
regression. The remaining three batches passed their original runs.

## Native Prompt Context planning and checklist evidence ownership

Business revision `dbcb0c50`. The native planner receives newly authored
state/event candidates, typed text/image parts or a canonical authored
extension message, and the portable canonical semantic spelling. Source
digests, revisions, event identity, stable titles, withdrawal/restoration,
frozen preamble, boundary exclusions, checklist echo coverage and rendered
history facts are calculated by the history owner. The typed additions
and updated coverage go directly into the existing generated publication
transaction, rather than back to Python. The unchanged route returns the
existing token and does not allocate a publication candidate. Exact active
visibility indices are reused by record token; the settled checklist view
is cached by the ordered immutable selected records and active turn, with
closed-history changes invalidating the cache.

Differential regressions compare complete retained records, frozen prefix,
source/coverage metadata, revision, message IDs and model-visible content.
They cover Unicode title escaping, duplicate titles, explicit revisions,
state withdrawal and restored missing coverage, event reuse/refusal,
boundary rebuild, image and artifact IR, scoped instructions, pending-call
refusal, checklist echo/fact transitions, selected old/new immutable pins,
and 120 randomized source/event snapshots. Both active and settled
history payload reads and the Python planner are forbidden on the tested
native path. The C++ exception-disabled driver checks unchanged tokens,
detached publication, reentrant stale rejection and old pin retention.
The actual two-turn default SSE runtime audit confirms native planning
without calling the portable planner during assembly.

Installed-wheel component timings in milliseconds (median of seven;
ten authored candidates including eight frozen instructions, a 12 KiB
preamble, 1 KiB per active message, twenty warm no-op rounds per sample).
The same `history/benchmark_prompt_context.py` script ran against the
previous installed business wheel and this exact installed business wheel:

| Active prefix | Old cold plan | Native cold plan | Old warm no-op | Native warm no-op | Old warm update | Native warm update |
|---|---:|---:|---:|---:|---:|---:|
| 32 | 0.7935 | 0.4757 | 0.4655 | 0.1165 | 0.7698 | 0.3015 |
| 256 | 0.9532 | 0.6058 | 0.4941 | 0.1190 | 0.8917 | 0.3994 |
| 1,024 | 1.7303 | 1.2169 | 0.6889 | 0.1333 | 1.6581 | 0.8601 |

The native warm no-op does not revisit the active message identities; a
changed publication still copies the locally owned contiguous batch.
These are component measurements, not complete-turn/model transport,
RSS, or instruction-cache timings. The installed resident extension
`.text` is 2,633,272 bytes (previously 2,483,704); model host
`.text` remains 459,688. Hardware I-cache measurements are unavailable
here (`perf` not installed, perf event access restricted); no I-cache
improvement is inferred.

Release CTest 39/39 after rebuilding all changed targets; exception-disabled
ASan/UBSan L1 driver passed. Actual TLC history round, turn publication,
and snapshot ledger checks completed 24/24 outcomes (8 safety and 16 required
mutant counterexamples), with generated relation and formal inventory
checks passing. Mypy: 102 contract files passed. The installed exact
business wheel passed 111 focused tests (23 deselected), including the
real default native SSE assembly and tool-result spill regressions,
portable/native parity and architecture boundaries. Private alternating
native/portable/native and portable/native/portable recovery sequences
each retained three settled turns. The non-payload live extension compiled
and declared the new capability disabled. No live Pal process,
Sidecar or user runtime configuration was changed or activated.

The four-batch full regression completed **9,172 passed, 109 skipped,
zero failures** (core-a 2,998/1, core-b 2,723/12, bunshin-a 1,833/44,
bunshin-b 1,618/52).

## Native record actions, terminal closure and stateless shape replay repair

Business revision `051dcd40`. Native discard and delivered reply
metadata publish locally; optional absent/unchanged operations issue no
candidate. The FF resident close effect consumes native status and the
terminal publication receipt, not the legacy returned L1 record. Physical
cut identity and message membership are read without Python record
materialization. Normal settlement enforces closed calls and preserves
the frozen prefix. Interrupted/aborted closure retains private draft
diagnostics, revokes only pending calls, filters authored tool contexts
using actual committed result IDs, and adds the protocol closure message
when needed. The generated closure ID is a native UUIDv4. Predecessor
rollback proofs bind owner, turn and successor token and are not usable
after intervening publication.

All four shape images export the same stateless typed replay-repair
descriptor. The native history owner obtains the exact trusted package
image, validates its independent ABI, invokes the pure shape operation
while the image is pinned, and releases it before publishing the new
record. Missing images and missing repair-entry refusals leave history
unchanged. No provider-specific replay switch was added to the native
history owner. Scope/replay source, accepted tool calls and committed
tool-context authority remain equivalent to the portable implementation.

Twelve differential cases cover reply/discard, normal settlement,
after-commit rollback, stale proofs, generated closure UUID/tool
protocol, incomplete draft diagnostics, and both interruption and abort
for each of the four shape images (including existing source payload
and Completion batched replay). They prohibit Python record
materialization, whole-record prepare and portable replay repair on
the native paths. Native C++ drivers prove message-batch identity reuse
on metadata-only replies, appended-draft discard, unchanged normal
settlement and early abort, and invoke all four actual shape repair
images from exception-disabled code. The default two-turn SSE runtime
audit forbids Python history reconstruction inside the native close
and delivered-reply operations.

Installed-wheel isolated record-action benchmark, median of seven,
milliseconds (active prefix messages each contain 1 KiB; both wheels
receive the same native-owned initial history; the discarded draft is
already appended before timing):

| Active prefix | Old reply | Native reply | Old discard | Native discard | Old settle | Native settle | Old interrupt | Native interrupt |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| 32 | 0.8365 | 0.0183 | 0.8063 | 0.0140 | 0.9911 | 0.0419 | 0.9739 | 0.0192 |
| 256 | 6.3627 | 0.0333 | 6.6865 | 0.0256 | 8.6216 | 0.0688 | 8.1984 | 0.0457 |
| 1,024 | 28.8882 | 0.0450 | 29.9347 | 0.0404 | 34.9680 | 0.1132 | 36.9464 | 0.0922 |

The previous resident effect used the whole-record compatibility
operations; the new route consumes local publication receipts. For the
unchanged inputs used here, the native message batch itself is reused.
The complete retained record and revision are checked outside each timed
operation. Reproduce via `history/benchmark_record_actions.py`.
This excludes provider transport, checkpoint IO, callbacks, complete-turn
latency and RSS; interrupted closures requiring replay repair are not
the fast unchanged-interrupt workload.

Exact installed instruction-section sizes in bytes:

| Image | Previous .text | Current .text |
|---|---:|---:|
| Resident extension | 2,633,272 | 2,686,968 |
| Native model host | 459,688 | 459,688 |
| Completion | 244,392 | 251,176 |
| Responses | 339,221 | 345,781 |
| Anthropic | 267,090 | 274,386 |
| Gemini | 282,642 | 289,602 |

Hardware I-cache counters remain unavailable locally; no I-cache
improvement is inferred.

Release CTest 40/40; exception-disabled ASan/UBSan record driver and
all four dynamic repair invocations passed. The existing generated
TurnPublication and HistoryRound models, snapshot ledger and new guarded
RecordClosureRollback model completed 29 actual TLC outcomes (9 safety,
20 required mutant counterexamples). The new model exercises stale
closure, stale/foreign rollback and pending-settlement guard mutants.
Formal inventory and generated relation conformance passed. Mypy: 102
contract files passed. The non-payload extension compiled and declared
both record-action and replay-repair capabilities disabled.
The exact installed business wheel passed 141 focused cases (23
deselected), including the native real SSE close/reply audit, actual
four-image repair parity and portable replay-persistence regressions.
Both private alternating native/portable/native and
portable/native/portable restart sequences retained three settled turns.
No live Pal process, Sidecar or user runtime configuration was changed
or activated.

The complete four-batch regression recorded **9,184 passed, 109 skipped,
zero remaining failures** (core-a 3,010/1, core-b 2,723/12, bunshin-a
1,833/44, bunshin-b 1,618/52). The original bunshin-a run had one
verified-HTTPS upload failure (libcurl SSL connect code 35) under
concurrent build/test load. Its isolated HTTPS rerun passed, followed
by a passing full bunshin-a rerun on the same business revision and
driver. The other batches passed their original runs. The transport
implementation was not changed in this tranche.

## Compiled stream envelopes for Completion, Anthropic and Interactions

The exact business commit `c1f94b1f` adds shape-owned compiled field and
event name DFAs to the three remaining native images. It shares the
existing common scalar/SIMD JSON token grammar with Responses. The
regular streaming envelope and delta objects are fixed typed slots,
not general ordered JSON objects; explicitly retained replay subtrees,
usage and tool data keep their ordered representation. Provider failure
details and Interactions bare terminal have explicit cold whole-object
branches; typed refusal does not invoke a fallback.

Verification:

- Exception-disabled native build and all 40 CTest tests passed.
- The expanded shape driver checks field order, escaped keys, Unicode,
  duplicate keys, bounds, null versus missing values, provider-error
  precedence, retained replay spelling, and differential reference/
  scalar/batched/AVX2/AVX-512 scanner observations, including malformed
  byte mutations. It also compares the typed delta allowlists with the
  actual former ordered-DOM predicate (including the easily confused
  empty string versus empty object/array distinction).
- The final shape driver, IR token reader and scanner passed ASan/UBSan
  with exceptions disabled.
- All 115 baseline/expected-mutant checks in the actual model-registry
  TLC suite passed, including generated relation checks for Anthropic
  block and Interactions step lifecycle. Repository formal inventory
  and domain mypy (102 source files) passed.
- All four Python batches passed: core-a 3,010/1, core-b 2,723/12,
  bunshin-a 1,833/44, bunshin-b 1,621/52 (passed/skipped), total
  9,187 passed and 109 skipped.
- A wheel from an exact `git archive c1f94b1f` built and installed
  privately. 137 loopback cases passed from that installation,
  including all shape tool/response replay and successor request
  parity against the portable Python codec, new empty-extension cases,
  provider failure, malformed events and default native runtime
  integration. The driver executables used the exact installed
  shape images and IR library. Both native/Python/native (mapped)
  and Python/native/Python (legacy) private three-turn restart
  sequences recovered the same settled history. No running user
  instance or runtime configuration was changed.

The isolated Release shape driver compared 150,000 events per side,
three representative delta envelopes per shape (text, reasoning or
signature, and tool arguments), selecting the same automatic scanner
on AMD Ryzen 5 7640HS. Five alternating, CPU-affined samples produced
the following wall-time medians with equal checksums:

| Shape | Ordered DOM + extraction (ms) | Compiled envelope (ms) | Less time |
|---|---:|---:|---:|
| Anthropic Messages | 78.739 | 68.477 | 13.0% |
| Gemini Interactions | 77.001 | 64.842 | 15.8% |
| OpenAI Completion | 146.518 | 117.932 | 19.5% |

These are parser-level measurements, not whole-turn performance.

Exact installed wheel sections, measured with GNU `size -A` in bytes:

| Image | Previous .text | New .text | Previous .rodata | New .rodata |
|---|---:|---:|---:|---:|
| Completion | 251176 | 274824 | 19280 | 25872 |
| Anthropic | 274386 | 290364 | 22976 | 32736 |
| Interactions | 289602 | 307266 | 23920 | 31536 |
| Responses | 345781 | 346293 | 43408 | 43408 |
| Common IR | 219957 | 219957 | 13528 | 13528 |

Typed stream recognition adds instructions and read-only tables to the
shape images while the common IR footprint is unchanged. No hardware
I-cache, allocation-count or whole-turn RSS improvement is claimed by
these measurements.

## Native TurnExecutor stagnation ownership

Business commit `824d8a06` replaces the native resident's unbounded Python
record history with an owner-local native ring of the largest required
recent window. The native main and transient side-turn owners are
independent. The typed verdict includes the immediately repeated-result
advisory, avoiding a second Python/native call for discovery advice.
Canonical fingerprint construction from authored Facade values remains
at that boundary. Explicit portable/sidecar paths retain their reference
implementation.

Verification:

- The actual resident links the business reducer compiled with
  `-fno-exceptions`; all 41 CTest tests passed. The native driver
  differentially checks 90,000 generated observation batches over 30
  policies against the unbounded reference and passed ASan/UBSan.
- Python/native parity includes nine policies (defaults, narrow and
  wider windows, repeated observations, independent Unicode turn IDs,
  empty batches, retirement and the legacy undersized-window failure).
  Real native resident and transient-side-turn tests cover owner
  selection, independent windows and retirement. Focused regression:
  43 passed, 6 skipped.
- Actual TurnProgram TLC generation/conformance and all 10 baseline
  and expected-mutant checks passed; the ring itself is a data reducer,
  not an alternative turn machine. Formal inventory and domain mypy
  (102 files) passed.
- The initial core-a batch rejected unreviewed dynamic capability
  access. `46a5515b` replaced the probe with an explicit typed
  attribute contract and explicit incompatible-module error, without
  extending the allowlist. The entire failed batch was rerun successfully.
  Final matrix: core-a 2,971/2, core-b 2,774/11, bunshin-a 1,833/44,
  bunshin-b 1,621/52 (passed/skipped), total 9,199 passed, 109 skipped.
- The exact final `46a5515b` archive wheel was privately built and
  installed. 74 installed loopback/runtime/compatibility cases passed
  (6 skipped). Native/Python/native mapped and Python/native/Python
  legacy three-turn restart sequences passed again. No active user
  instance or runtime configuration was changed.

The included `live/benchmark_turn_guard.py` exercises 150,000 freshly
authored digest records in one deliberately long synthetic turn;
both modes import the same exact installed `824d8a06` native module.
Five alternating CPU-affined process samples on Ryzen 5 7640HS gave:

| Mode | Median elapsed (ms) | Median additional process high-water (KiB) |
|---|---:|---:|
| Portable unbounded history | 439.894 | 55,680 |
| Native bounded window | 295.383 | 256 |

Both modes produce checksum 75,000. This is 32.9% less elapsed time
for the isolated observation-and-record-construction path; the
synthetic long turn exposes the structural retention difference,
not a measured 54 MiB reduction of an ordinary Pal process.
Canonical hashing/tool work and whole-turn behavior are not benchmarked.

Exact installed resident image sections in bytes (previous `c1f94b1f`
versus `824d8a06`): .text 2,686,968 -> 2,713,144; .rodata 66,376 ->
66,440. No hardware I-cache improvement is claimed.

## Shape-certified terminal replay, portable value parity and worker memory scope

Business commit `405baa4e` advances the shape image ABI to 13 and keeps
certified terminal replay on the exact detached native response pin.
The semantic facts receipt intentionally omits both accepted and
source replay JSON. Its shape-owned proof is checked against the
selected endpoint. No provider identity or replay policy enters HTTP.
The portable budget value fingerprint and authored replay-rebinding
contracts are preserved by `3fe45741` and `80e78068`; neither fix
extends dynamic-access exceptions. An authored rebound replay is
detached compatibility data, never a certification of the original
native response. Gemini's prior native missing/null arguments acceptance
is normalized within its shape with exact original source evidence;
the already-existing bare portable representation differences for
these inputs are explicitly tested.

The exact final snapshot `913feb63` includes the OpenSSL worker-local
cleanup discovered by Memcheck. Verification:

- Exception-disabled IR/shape build and all 41 CTest tests passed.
  The no-exception driver checks the typed semantic receipt against the
  full encoding, certified/unproven authority and accepted/source replay
  evidence. The actual model registry/shape TLC checker passed all 115
  baseline and expected-mutant cases; the snapshot capture and ledger
  checkers passed all 6 and 16 cases respectively, with generated-relation
  conformance. No lifecycle topology changes.
- The amended terminal driver and the snapshot capture driver passed
  ASan/UBSan. Domain mypy (102 files), formal inventory and architecture
  contracts passed.
- The initial terminal matrix exposed portable fingerprint and authored
  replay alias compatibility regressions, which were corrected and
  exercised directly. The final exact matrix was run again after the
  alias fix and worker cleanup: core-a 2,971/2, core-b 2,774/11,
  bunshin-a 1,833/44, bunshin-b 1,624/52 (passed/skipped), total
  9,202 passed and 109 skipped.
- A wheel from exact `913feb63` archive built and installed privately.
  170 installed shape/model/runtime/snapshot cases passed (1 skipped).
  Ordinary native two-turn runtime tests assert no replay materialization;
  direct shape tests read exact replay after image/host closure. Both
  native/Python/native mapped and Python/native/Python legacy three-turn
  restart sequences recovered the same settled history.
- No active user instance or runtime configuration was changed.

The isolated Release driver `--benchmark-terminal-facts` compares
12,000 terminal encodes per sample with the same semantic checksum,
five alternating CPU-affined samples on Ryzen 5 7640HS:

| Opaque replay member | Full encode median (ms) | Semantic facts median (ms) | Full JSON bytes/receipt | Facts JSON bytes/receipt |
|---|---:|---:|---:|---:|
| 4,096 bytes | 450.666 | 180.431 | 5,015 | 758 |
| 65,536 bytes | 2,663.668 | 105.532 | 66,455 | 758 |

These are isolated C++ encoding measurements (not provider or whole-turn
latency); the small typed locator and native capsule are not included
in the JSON byte counts.

### Whole resident paired measurement

The exact installed `3fe45741` wheel was also exercised using the same
private loopback benchmark as earlier, default native versus explicit
portable backend, identical final L1 content and no real provider calls.
This is a single paired run on the same workstation during other
development activity, not a controlled incremental comparison to an older
native commit. PSS covers only the resident process, not sidecars/client.

| Workload | Metric | Python | Native |
|---|---|---:|---:|
| 40 loopback SSE turns | Resident CPU seconds | 4.88 | 2.13 |
| | Response p50 ms | 124.90 | 95.07 |
| | Response p95 ms | 207.75 | 130.73 |
| | Warm idle PSS MiB | 176.09 | 158.79 |
| | Settled PSS MiB | 181.58 | 171.36 |
| | Sampled peak PSS MiB | 181.58 | 171.52 |
| 25 stub turns | Resident CPU seconds | 1.68 | 2.03 |
| | Response p50 ms | 72.92 | 120.35 |
| | Response p95 ms | 111.28 | 174.99 |
| | Warm idle PSS MiB | 148.54 | 157.65 |
| | Settled PSS MiB | 150.65 | 164.71 |

For the loopback workload this is 56.4% less resident CPU, 23.9% lower
median latency, and about 10.2–17.3 MiB less resident PSS. The pure stub
still exposes native fixed overhead when there is no actual wire work;
no universal speed or memory improvement is claimed.

Exact installed image sections (before: `46a5515b`; after:
`913feb63`; bytes):

| Image | Previous .text | New .text | Previous .rodata | New .rodata |
|---|---:|---:|---:|---:|
| Resident | 2713144 | 2716536 | 66440 | 66504 |
| Common IR | 219957 | 220789 | 13528 | 13560 |
| Model host | 459688 | 459752 | 22410 | 22410 |
| Completion | 274824 | 274984 | 25872 | 25872 |
| Anthropic | 290364 | 290140 | 32736 | 32736 |
| Responses | 346293 | 346293 | 43408 | 43408 |
| Interactions | 307266 | 308450 | 31536 | 31536 |

No hardware instruction-cache performance claim.

### Unsuppressed Valgrind acceptance

The user requested an end-to-end Memcheck gate. Valgrind 3.24.0 and the
matching Debian libc debug package were extracted privately, without
changing the system package installation. Runs used
`--leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=definite,indirect --track-origins=yes --error-exitcode=99`.
The raw logs are in `/var/tmp/pal-valgrind.heQD/` on this workstation.

- Native shape validation, turn guard, execution gate, journal and
  snapshot ledger standalone drivers: no lost blocks, all allocations
  freed, 0 errors. Fifteen actual native shape tool/replay/cancellation/
  malformed loopback cases and 31 IR tests (51 driver subprocesses) also
  passed with zero Memcheck errors.
- The pre-fix native snapshot capture driver independently reproduced
  160 definite bytes (4 blocks), 13,710 indirect bytes (62 blocks),
  35 errors. In the real integrated tool round, leak stacks also named
  `RAND_bytes_ex`, OpenSSL error/provider state, and the native
  `FileAwaitable::work` on a libuv worker.
- `913feb63` adds a worker-local RAII `OPENSSL_thread_stop()` scope.
  This releases thread resources at the physical callback boundary,
  before returning the global worker to libuv, rather than pretending
  that an FF completion retires that worker. It does not call global
  `OPENSSL_cleanup` or destroy the Writer's explicitly owned digest.
  The corrected standalone driver had 7,081 allocations and 7,081
  frees, 0 bytes at exit, 0 errors. The [OpenSSL lifetime documentation](https://docs.openssl.org/3.5/man3/OPENSSL_init_crypto/)
  describes the thread-local cleanup API.

The real installed native integrated tool runtime test passed before and
after the correction. Unsuppressed process-exit results:

| Run | Definitely lost | Indirectly lost | Possibly lost | Memcheck error contexts |
|---|---:|---:|---:|---:|
| Integrated tool before worker fix | 3,648 B | 8,942 B | 1,264 B | 59 |
| Integrated tool after worker fix | 2,584 B | 0 B | 1,344 B | 22 |
| Native CLI, 6 SSE turns + warmup, final wheel | 240 B | 0 B | 1,216 B | 3 |
| Portable CLI, same workload/final wheel | 2,600 B | 0 B | 9,088 B | 22 |

Both private CLI runs fully settled seven turns including warmup and
produced a valid checkpoint. Both still exit Memcheck with code 99
because the unsuppressed process has residual definite losses.
The corrected integrated tool test itself passed. The native worker
OpenSSL loss contexts disappeared, as did all indirect loss. The
remaining integrated definite allocations are 160 B in Pydantic Core,
2,360 B in cryptography's Rust extension, and one 64 B glibc dynamic
loader scope allocation whose stack enters CPython's import machinery;
that last allocation is not independently isolated yet. Remaining
possible-loss stacks belong to Pydantic Core, cryptography and rpds.
No memory-access error was reported in these final runs.

Independent imports reproduce 240 definite bytes in `pydantic_core`,
2,360 definite bytes in `cryptography.hazmat.bindings._rust`, and the
48-byte possible rpds allocation. A combined import reproduces 2,600
definite bytes and 22 contexts. Bare Python and standalone
`import _pal_native_resident` both have zero Memcheck error contexts
and no definite/indirect loss. Therefore the observed native worker
leak is fixed and the remaining external allocations are reported
rather than suppressed; whole-process leak freedom is **not** claimed.
The final all-native migration acceptance must rerun this gate.

## Detached terminal semantic parts — `7ee44261`

The certified terminal transfers the exact response/replay pin, text facts,
part count and ordered tool locators. It does not serialize the tool
arguments or remaining semantic parts to build another Python response.
The addressed tool Facade reads the exact call once; explicit full-message
or replay readers retain observable values. All four native shapes were
checked against the portable projections, including locator refusal, lazy
materialization, authored transformations and replay fingerprint parity.

- Exact compact development build, linked native no-exception IR/shape
  driver, 41/41 CTest tests, ASan/UBSan shape driver, formal inventory and
  relation conformance, 115 model-registry and 10 turn-program TLC runs
  (including the expected counterexample cases) passed. Architecture:
  21 passed; mypy: 102 source files. The terminal-parts reducer adds no
  lifecycle state machine.
- Focused developer/runtime regressions: 197 passed. Full private Python
  regression: core-a 2,971/2 skipped; core-b 2,774/11 skipped; bunshin-a
  1,833/44 skipped; bunshin-b 1,624/52 skipped. Total 9,202 passed, 109
  skipped. The runtime tool-round test forbids full semantic-parts reads
  and verifies exactly one addressed call read and native result publication.
- Built and installed a wheel from the exact commit in an isolated target:
  170 installed model/runtime/snapshot tests passed, 1 skipped. Both
  native→portable→native and portable→native→portable checkpoint restart
  sequences settled three turns. No active runtime was modified.
- Valgrind 3.24: the native shape driver freed all 2,165,498 allocations,
  0 remaining bytes, 0 errors. Exact installed integrated real tool-round
  test passed under Memcheck. Unsuppressed process totals: 2,664 B definite,
  0 B indirect, 1,264 B possible; 23 error contexts, exit 99. The definite
  loss stacks account for 240 B in Pydantic Core, 2,360 B in cryptography's
  Rust extension, and the previously observed 64 B glibc loader scope
  allocation; no native-owned lost block or invalid access was observed in
  this workload. The loader allocation remains unisolated. No new
  suppressions were added and whole-process leak freedom is not claimed.

Local terminal encoding benchmark, five alternating-order samples of 12,000
receipts each, comparing the preceding semantic JSON encoder with the new
summary encoder on the same sealed response (both omit replay). Text bytes
include summary JSON, answer/reasoning text and call ID text, not tuple/pin
object overhead or the numeric locator positions:

| Tool argument text | Previous median | Summary median | Speedup | Previous/summary text bytes per receipt |
|---|---:|---:|---:|---:|
| 4 KiB | 231.706 ms | 86.434 ms | 2.68× | 4,894 / 695 |
| 64 KiB | 1,604.785 ms | 83.432 ms | 19.23× | 66,334 / 695 |

These are local encoding measurements, not per-turn latency, total RSS or
network throughput. Exact installed release image `size -A` compared with
`913feb63`: extension `.text` 2,716,536 → 2,720,696 B, `.rodata`
66,504 → 66,600 B; IR `.text` 220,789 → 223,861 B, `.rodata` 13,560 →
13,752 B. Model host sections unchanged. No I-cache improvement is
inferred from these sizes.

## Accepted batch pin and FF schedule — `b39fb314`

The production Accept receipt now supplies the exact shape-certified native
response pin, not the Python call-ID inventory. The typed Portal converter
extracts the ordered call IDs and submits the existing `Batch` to FF. Four
shape fixtures each drive the actual FF resident through a two-call batch
and demonstrate ordered Invoke/Seal/next-round delivery with no terminal
parts or call-argument read in the scheduling path. A separate integrated
real tool round forbids even the Python call-ID property and verifies the
native pin receipt followed by the answer receipt. Mixed receipt forms and
an invalid native capsule are rejected; the latter settles the pending
attempt as one uncertain schema fault and never invokes a tool.

- Release native and minimal (without model service) extension builds,
  41/41 CTest, 10 actual TLA+/TLC checks of the unchanged Jacquard
  TurnProgram relation (including expected mutant counterexamples),
  formal inventory, 21 architecture tests and mypy/102 source files passed.
  Focused runtime/effect tests: 52 passed.
- Full private Python matrix: core-a 2,971/2 skipped; core-b 2,778/11
  skipped; bunshin-a 1,833/44 skipped; bunshin-b 1,624/52 skipped.
  Total 9,206 passed, 109 skipped.
- Exact archived-wheel installation: 199 installed model/runtime/
  snapshot/effect tests passed, 1 skipped. Both cross-backend checkpoint
  restart sequences passed with three settled turns.
- Native shape driver Memcheck: all 2,165,498 allocations freed, zero
  remaining bytes, 0 errors. Installed real integrated tool-round under
  Memcheck: test passed; unsuppressed totals 2,544 B definite (22
  blocks), 0 B indirect, 1,384 B possible, 22 error contexts, exit 99.
  The definite stacks were 240 B Pydantic Core, 2,240 B cryptography Rust
  extension, 64 B glibc loader scope allocation. No invalid memory access
  or Pal-native-owned lost block was observed; whole-process leak freedom
  is not claimed. The prior unisolated loader allocation remains noted.
- Exact release extension `size -A`: `.text` 2,720,696 → 2,721,656 B,
  `.rodata` 66,600 → 66,696 B. No whole-runtime or I-cache speedup inferred.

## Accepted-batch authored tool context — `da53bf55`

The native history owner constructs user-context records from the exact
accepted response pin and grouped authored body/metadata/artifact values.
The C++ differential driver compares complete record bytes against the
existing context-append route after two committed results, tests stale
response/group-count/duplicate-artifact/empty-body refusals and proves
idempotent retry and conflicting retry refusal. The real native tool round
rejects an extra group, publishes exactly once, preserves the revision on
identical retry, overwrites forged source fields and exposes the new user
context only after its committed tool result. During publication the test
forbids Python history reads, replacement and reference materialization.

- Release no-exception driver and 41/41 CTest passed; the existing
  history-round, history-cut and turn-program relations passed 4, 4 and 10
  actual TLC checks respectively (including expected mutant counterexamples).
  No new lifecycle machine is introduced. Architecture and mypy checks
  passed on the exact staged source (21 tests, 102 source files).
- Full private matrix: core-a 2,971/2 skipped; core-b 2,779/11 skipped;
  bunshin-a 1,833/44 skipped; bunshin-b 1,624/52 skipped. Total 9,207
  passed, 109 skipped. Both cross-backend checkpoint restart sequences
  passed on the exact installed wheel, three settled turns each.
- Exact archived-wheel native model/runtime/effect/snapshot suite: 200
  passed, 1 skipped. An independent installed artifact/Bunshin suite:
  66 passed. An additionally mixed-order run had 260 passed, 1 skipped
  and six Bunshin tests failing with an ArtifactRef identity/metadata
  lookup problem. The same six failures reproduce on the preceding exact
  `b39fb314` source when a native runtime test precedes the artifact and
  Bunshin tests (61 passed, six failed); they do not reproduce when that
  pair runs independently (66 passed), and the official four-batch
  matrix is green. No sidecar implementation was changed to hide this
  preexisting mixed-order issue.
- Valgrind native table driver: 324,036 allocations and 324,036 frees,
  zero remaining bytes, zero errors. The exact installed real authored
  context/tool-round test passed under Memcheck: 2,664 B definite, zero
  indirect, 1,264 B possible, 23 error contexts, exit 99. Definite loss
  stacks: Pydantic Core 240 B, cryptography Rust extension 2,360 B,
  glibc loader scope 64 B (still not independently isolated). No invalid
  memory access or Pal-native-owned lost allocation was observed in this
  workload. No new suppression; whole-process leak freedom not claimed.
- Exact release extension `.text` 2,721,656 → 2,747,768 B; `.rodata`
  66,696 → 67,304 B. No I-cache claim.

## Native resident semantic checkpoint validator — `7d62f43f`

The versioned resident checkpoint policy validates/render its semantic
checkpoint in C++ and retains the existing Python durable proposal/L2
owner. Wrapper/trailing-comma handling, exact field/refusal diagnostics,
Unicode text, source snapshot deduplication/last-source identity, and
complete rendered continuity are checked against the portable policy.
The native control transaction also performs a real semantic compact
and commit with the new validator; Bootstrap selects that policy only
when the extension declares it. The deterministic differential test
contains 300 generated cases; a separate draft run compared 1,500 cases
with no difference within the admitted finite UTF-8 JSON domain.

- Exact release and minimal native builds, 41/41 CTest, 7 compact-run,
  4 history-cut and 10 turn-program actual TLC runs (including expected
  mutant counterexamples), formal inventory, 21 architecture tests and
  mypy/102 source files passed. Focused semantic/runtime regressions: 97
  passed. The preceding `da53bf55` table driver also passed its exact
  UBSan build/run and the minimal extension build.
- Full private Python matrix (partition rebalanced by the new tests):
  core-a 3,106/1 skipped; core-b 2,671/12 skipped; bunshin-a 1,833/44
  skipped; bunshin-b 1,624/52 skipped. Total 9,234 passed, 109 skipped.
- Exact archived-wheel native model/runtime/effect/checkpoint suite:
  232 passed, 1 skipped. Both cross-backend restart sequences settled
  three turns. No active runtime was modified.
- Native no-exception table driver with checkpoint validation under
  Memcheck: all 324,245 allocations freed, zero bytes, zero errors.
  Installed native semantic compact transaction **and** real authored
  tool-context round passed together under Memcheck; unsuppressed
  process totals 2,664 B definite, 0 B indirect, 1,264 B possible,
  23 error contexts, exit 99. Definite stacks: Pydantic Core 240 B,
  cryptography Rust extension 2,360 B, glibc loader scope 64 B. No invalid
  memory access or Pal-native-owned lost allocation was observed. The
  loader allocation remains unisolated. No new suppressions; whole
  process leak freedom is not claimed.
- Release extension `.text` 2,747,768 → 2,775,352 B, `.rodata`
  67,304 → 68,904 B; no I-cache claim.

Exact installed checkpoint validator benchmark, CPU-affined process CPU
milliseconds, five alternating-order samples including the Python cold
L2 construction (same validated rendered text in each run):

| Input continuity text | Validations/sample | Portable median | Native median | Local speedup |
|---|---:|---:|---:|---:|
| 4 KiB | 250 | 62.103 ms | 11.286 ms | 5.50× |
| 64 KiB | 80 | 274.221 ms | 29.873 ms | 9.18× |

Exact installed whole-resident paired private loopback benchmark, same
machine and workload on both backends; the resident process only, not
sidecars, and not external model/network latency. Both pairs produced
identical settled L1 and valid checkpoints, with one warmup plus the
measured requests:

| Workload | Backend | Resident CPU s | p50 ms | p95 ms | Idle PSS MiB | Settled PSS MiB |
|---|---|---:|---:|---:|---:|---:|
| SSE, 40 turns | Python | 4.23 | 109.20 | 174.92 | 182.38 | 187.30 |
| SSE, 40 turns | Native | 1.84 | 78.84 | 84.44 | 162.88 | 175.37 |
| Stub, 25 turns | Python | 1.50 | 67.31 | 97.06 | 154.04 | 155.88 |
| Stub, 25 turns | Native | 1.92 | 108.27 | 140.35 | 160.41 | 166.02 |

SSE local resident CPU fell 56.5%, while the explicitly synthetic stub
remains slower and larger under native composition. These are paired
measurements of this release, not a universal speedup or a claim that all
remaining Python hot paths have already been removed.

## Exact native frozen compact span proof — `accf6114`

The resident turn table owns a detached, immutable submission-span proof.
Capture reads only the frozen prefix, not the mutable R tail. Subsequent
native validation compares the owner, cut and diagnostic stamp and
reuses the exact sealed span identity; an altered active boundary only
requires comparing its frozen prefix. The structural comparison retains
JSON representation and order, metadata and instruction scope. The
portable reference also includes instruction scope in its stamp. Reset
and retirement release the proof. Tests reject forged coordinates and
metadata/scope changes and accept legal R growth without Python history
reads on native validation.

- Exact Release and minimal builds, 41/41 CTest, 125 focused tests,
  architecture 21 tests, mypy 102 source files, formal inventory, and
  actual TLC compact-run (7), history-cut (4), and history-round (4)
  including expected mutant counterexamples passed.
- Full private matrix: core-a 2,991/2 skipped; core-b 2,790/11 skipped;
  bunshin-a 1,833/44 skipped; bunshin-b 1,624/52 skipped. Total 9,238
  passed, 109 skipped. Exact installed wheel: 236 passed, 1 skipped;
  both cross-backend checkpoint restart sequences settled three turns.
- Native table driver under Memcheck: 325,718 allocations and frees,
  zero remaining bytes and zero errors. Four frozen-span cases and the
  real authored tool-context round passed together on the exact wheel
  under Memcheck. Process totals: 2,664 B definite, 0 B indirect,
  1,264 B possible, 23 error contexts, exit 99. Definite stacks:
  Pydantic Core 240 B, cryptography Rust extension 2,360 B, glibc loader
  scope 64 B (not independently isolated). No native lost allocation
  or invalid access observed in this workload; no new suppression and
  no whole-process leak-free claim.
- Release extension .text 2,775,352 -> 2,790,776 B; .rodata
  68,904 -> 69,288 B; no I-cache claim.

Exact installed CPU-affined local validation benchmark: 128 settled
turns, 4 KiB of text per turn, 150 validations/sample, five alternating
samples, same verdict on each backend. The portable side rehashes the
frozen span, the native side validates the bound proof.

| Case | Portable CPU median | Native CPU median | Local speedup |
|---|---:|---:|---:|
| Settled span | 173.052 ms | 0.390 ms | 444x |
| Grown active boundary | 638.143 ms | 2.600 ms | 245x |

These timings are for repeated proof validation, not whole compact or
turn latency. The initial cold capture and physical install remain
separate costs.

## Static FF blueprints and runner views — `4008ef51`

The resident file-operation blueprint and the HTTP and WebSocket test
drivers use constant-initialized blueprints with image lifetime. Each
runner borrows a view. Per-operation completion state belongs to the
receiver. The Pal adapter supplies the pinned library's built-in inline
executor type to the constexpr overload of await.

- Release and minimal builds passed. CTest passed 41/41. Focused port
  regressions passed 42 with 18 environment-dependent skips.
- Four regression batches passed 9,238 with 109 skipped. The exact
  installed wheel passed 222 focused tests. Both cross-backend restart
  sequences settled three turns.
- Native snapshot capture under Memcheck freed all 7,073 allocations,
  with zero errors. The installed snapshot capture and tool-context round
  both passed under Memcheck. The process reported 2,584 B definite,
  zero indirect and 1,344 B possible in 22 error contexts, exit 99.
  Definite-loss stacks attributed 2,280 B to the cryptography Rust
  extension, 240 B to Pydantic Core and 64 B to the loader scope.

## Physical compact installation on native L1 — `f45b774d`

Compact publication now splices complete, unchanged R records into the
prepared successor. The table assigns fresh tokens to the summary and
changed boundary or folded draft. An epoch check rejects stale prepared
installs. Snapshot owners receive validated pins for the changed records
and the identities of retired records in a single transfer. The portable
observer contract remains available for full old/new record listeners.

- CTest passed 41/41. Both release and minimal builds passed. The table
  driver compared visible record bytes with full replacement and checked
  stale rejection, token stability, subsequent draft updates and the
  checkpoint delta. The installed wheel passed 228 tests and both
  cross-backend restart sequences. The packaged source differs from the
  development commit only in the verification document.
- Four full regression batches passed 9,244 with 109 skipped
  (3,096/1, 2,691/12, 1,833/44, 1,624/52). Formal inventory and
  actual TLC checks passed for compact run (7), history cut (4), history
  round (4), snapshot ledger (16) and turn publication (9), including
  their expected mutant counterexamples. Architecture passed 21 tests
  and mypy checked 102 source files.
- The release table driver freed all 331,649 allocations with zero
  Memcheck errors. The installed compact cases and real tool-context
  round passed together (7 tests). The process reported 2,664 B
  definite, zero indirect, 1,264 B possible, 23 contexts and exit 99.
  Definite-loss stacks attributed 2,360 B to the cryptography Rust
  extension, 240 B to Pydantic Core and 64 B to the loader scope.
- CPU-affined installed-wheel benchmark, five alternating samples per
  size, 128 retained R records. Median commit CPU for 4 KiB per record
  was 9.824 ms on the full replacement path and 0.416 ms with native
  publication. For 64 KiB it was 55.778 ms and 0.419 ms respectively.
  The timed interval covers commit and excludes history setup.

## Closed-prefix selection for a smaller compact request — `cdcb26e2`

The native history owner selects the portable upper median of eligible
closed response positions, bounded by the published floor and the
frozen capture. The admitted non-summary floor can be returned directly.
Exact stale proofs, invalid coordinates and exhausted searches have
distinct outcomes. The new tests cover empty and seeded floors, a
previously admitted floor, tool groups, exhaustion, even candidate
counts, out-of-range cuts and a proof retained across reset.

- Release and minimal builds, 41/41 CTest and the full regression matrix
  passed. The four batches reported 2,997/2 skipped, 2,795/11 skipped,
  1,833/44 skipped and 1,624/52 skipped (9,249 passed, 109 skipped).
- Exact packaged code passed 71 focused tests and both three-turn
  cross-backend restarts. Actual compact run, history cut, history round
  and turn publication TLC checks passed, including mutant checks.
- Five native restriction tests and a real tool round passed together
  under Memcheck. Process totals were 2,664 B definite, zero indirect
  and 1,264 B possible with 23 error contexts, exit 99.

## Windowed history index and visible boundary projection — `1eccd598`

L1 range reads carry the total extent and just the selected identities
through Portal. The native table clips signed slice bounds and seeks
from the closer end of its record list. At an intra-turn cut the cold
read encodes only the selected visible messages, retaining the record
metadata, state and visible revision. A live draft participates only
when its position is selected. The optional boundary receipt represents
an exhausted slice. Full-record cache entries retain their original
scope. Tests compare both sides to portable history, inspect the
outgoing message identities and reject reads through a stale token.

- Release/minimal builds and 41/41 CTest passed. The focused suite
  including architecture checks passed 158 tests. Mypy passed for
  102 source files. Full batches reported 3,116/1 skipped, 2,679/12
  skipped, 1,833/44 skipped and 1,624/52 skipped (9,252/109).
- Installed wheel passed 74 tests and both three-turn cross-backend
  restart sequences. The initial integrated Memcheck tool case failed
  before reaching the tool because the temporary Unix socket pathname
  exceeded the OS limit. With a short private temporary root, the three
  boundary cases and the real tool round all passed under Memcheck.
  Process totals were 2,664 B definite, zero indirect and 1,264 B
  possible in 23 error contexts, exit 99.
- CPU-affined installed bench, 25 cold view reads/sample, five
  alternating samples, 512 KiB in the opposite half of the boundary.
  The median process CPU for the left projection was 51.202 ms through
  full record decoding and 1.195 ms with native slicing. For the right
  projection it was 47.663 ms and 0.667 ms. The comparison checks
  identical projected records on every read.

## Admission revision and typed inspection — `b62963c8`

Resident view listeners read the published revision. Explicit scheduler
inspection retains the Python snapshot contract through a typed Portal
converter. A new immutable view is allocated only when an observed field
changes. Every wake still reaches the observer.

- The release and minimal builds passed, as did 41/41 CTest cases, 55
  focused regressions, 24 boundary and host checks, and the 102-file
  mypy contract check. Full batches passed 3,003/2 skipped, 2,793/11
  skipped, 1,833/44 skipped and 1,624/52 skipped (9,253/109).
- The installed wheel passed 92 cases and both three-turn cross-backend
  restarts. The integrated Memcheck process passed both functional cases
  and exited 99 with 2,664 B definite, zero indirect and 1,264 B
  possible across 23 error contexts.

## Resident control observations — `22e48e0a`

Status, background admission, maintenance, effects drain, active turn
identity and exact exclusive lease checks now read the FF resident's
immutable publication. The capability is selected before admission.
The parity test compares idle, queued, running, finalizing, temporary
turn and barrier observations against the public snapshot and forbids
its construction in the new query paths. Malformed probe tags and
noncanonical or stale lease references are covered.

- The four full batches passed 3,142/1 skipped, 2,655/12 skipped,
  1,833/44 skipped and 1,624/52 skipped (9,254/109). The release and
  minimal builds passed, with 41/41 CTest, 21 architectural checks,
  and a successful 102-file mypy check. The installed wheel passed 59
  targeted tests and both three-turn cross-backend restarts. Jacquard
  regeneration and 11 actual resident/turn TLC cases passed, including
  expected mutant counterexamples.
- In an installed, CPU-affined microbenchmark with 16 held barriers,
  seven alternating samples of 25,000 reads gave median thread CPU
  of 1.538 to 0.103 microseconds for maintenance and 2.549 to
  0.630 microseconds for the full control status. Each comparison
  checked equal values before timing.
- Without suppressions the C++ resident driver freed all 355 allocations
  and reported zero errors. The installed control test and real host
  tool round both passed in a single Memcheck process, with 2,600 B
  definite, zero indirect, 8,928 B possible and 22 contexts (exit 99).
- Fresh native and portable processes each completed two private loopback
  SSE turns, shut down and restored both settled turns from checkpoint.
  Without suppressions, native reported 240 B definite, zero indirect and
  1,216 B possible in three error contexts. Each definite allocation
  stack passed through pydantic_core. The portable process reported
  2,600 B definite, zero indirect and 9,008 B possible in 22 contexts.
  Both process-level Memcheck runs exited 99.

## Publish a complete active boundary — `91b6c186`

Both selectors advance an intra-turn cut only over complete messages.
Publishing that position now reuses the selected record. An optional
reentrant budget guard still checks its exact source before publication.
The new parity regression checks the cold native record token, left and
right messages, cut revision, and the unaccepted streaming tail. It
forbids record readback while publishing or repeating the promotion.

- All four batches passed 3,142/1 skipped, 2,656/12 skipped, 1,833/44
  skipped, and 1,624/52 skipped (9,255/109). The installed wheel passed
  141 history and replay tests and both three-turn cross-backend restarts.
  Actual history cut, round and turn publication TLC suites passed all
  17 checks. This change uses the previously verified native selector.
- For 25 cold active promotions per sample, each with 512 KiB of complete
  text and a trailing streaming draft, median thread CPU went from
  1.436–1.463 ms to 0.027–0.032 ms over two samples per version.
  Each timed call advanced to the same two-message position.
- Four boundary tests and one real host tool round passed in the
  unsuppressed Memcheck process. Exit 99, 2,600 B definite, zero
  indirect, 8,928 B possible, and 22 error contexts.

## Delivered channel preview buffer — `26ccc830`

The native turn reserves code-unit storage before handing a fragment to
the channel, then records it after the delivery call returns. Reconciliation
returns the matched Python character count. The accepted suffix and terminal
remain channel effects. The buffer keeps capacity across rounds and promotes
its unit width for mixed Unicode. Explicit text inspection retains the
compatibility string, including NUL and isolated surrogates. Rejected
allocation and failed async channel delivery preserve the observed prefix.

- Release/minimal builds, 41/41 CTest, 21 architecture checks and the
  102-file mypy contract check passed. Full batches passed 2,984/2
  skipped, 2,821/11 skipped, 1,833/44 skipped and 1,624/52 skipped
  (9,262/109). The installed wheel passed 64 tests and both cross-backend
  three-turn restart sequences.
- Installed CPU-affined microbenchmark, seven alternating samples with
  16 characters per fragment. At 32 ASCII fragments the previous append
  and final prefix check took 0.0030 ms, the native calls 0.0043 ms.
  At 1,024 fragments the times were 0.150 and 0.093 ms. At 8,192 fragments
  they were 53.749 and 1.077 ms. For mixed CJK/emoji at 8,192 fragments
  they were 117.068 and 1.448 ms. Each run checked the accepted suffix.
  These are buffer and reconciliation costs with channel I/O excluded.
- The exception-disabled standalone buffer exercise finished unsuppressed
  Memcheck with all 13 allocations freed and zero errors. The seven
  preview tests and the installed real tool round passed together under
  Memcheck with 2,664 B definite, zero indirect and 1,264 B possible in
  23 contexts (exit 99). A fresh resident completed two private loopback
  SSE turns, shut down and restored both settled turns. Its Memcheck
  totals were 240 B definite, zero indirect and 1,216 B possible in
  three contexts (exit 99).

## Registered user input at the resident boundary

At `527f4246` an admission bound to an owner-held user envelope queues its
identity and binding. Inline admission continues to distinguish an explicitly
empty string from an absent body. Corpus fixtures require inline text. The
first full run caught two probes still treating that field as a plain string.
At `456030a1` both probes require the inline value before emitting bytes.
The complete corpus rerun passed 292 tests.

- Full corrected batches passed 2,984/2 skipped, 2,822/11 skipped,
  1,833/44 skipped and 1,624/52 skipped (9,263 passed, 109 skipped).
  Release and minimal builds, 41 CTest cases, architecture and mypy passed.
  The resident verifier exercised reference admission, explicit inline
  admission, sanitizer builds and forbidden-construction probes. GCC
  warned about its TSan instrumentation of atomic thread fences.
- Resident topology and turn program TLC checks passed, including the expected
  counterexamples. The ordinary and restart fixtures matched the Python
  observable projection. Structural trace comparison still reported differences.
  The installed wheel passed 61 tests and both three-turn cross-backend restarts.
- For 32 queued messages, median CPU-affined admission time across seven
  alternating samples went from 0.266 to 0.257 ms for 256-byte inputs and
  from 10.241 to 0.085 ms for 512 KiB inputs. This measurement excludes
  execution and delivery.
- Standalone resident Memcheck freed all 355 allocations with zero errors.
  The integrated tool and interjection tests passed with 2,600 bytes definite,
  zero indirect and 9,008 possible in 22 contexts (exit 99). A private
  loopback SSE resident restored both settled turns with 240 bytes definite,
  zero indirect and 1,216 possible in three contexts (exit 99).

## Indexed terminal text at the model boundary — `3e856943`

The terminal index carries byte counts and exact tool locators. Its two
text readers independently verify the requested extent on the pinned response.
A single nonempty segment decodes in place. Multiple nonempty segments
share a single temporary join buffer during that read. Tests cover mixed
Unicode and NUL, empty and redacted parts, changed extents, wrong pins,
legacy receipts and reading after host shutdown across all four shapes.

- Release/minimal builds and 41 CTest cases passed. Full batches passed
  2,984/2 skipped, 2,822/11 skipped, 1,833/44 skipped and 1,624/52 skipped
  (9,263 passed, 109 skipped). Architecture checks passed 21 cases and
  mypy checked 102 files. The model registry/host TLC suite verified its
  generated relations, 29 safety runs and 86 expected counterexamples.
- The wheel built from the identical runtime sources passed 41 installed
  tests and both independent three-turn cross-backend restart sequences.
  In a separate local process comparison both backends produced identical
  settled L1 content over six SSE turns including warmup. Across five
  measured replies, Python/native median latency was 65.1/72.6 ms and
  settled resident PSS was 183,051/165,030 KiB. Concurrent regression jobs
  shared this machine. Sidecars and clients were outside the PSS sample.
- Isolated C++ terminal receipt construction, median thread CPU over seven
  alternating pairs pinned to one CPU. At 32 bytes each of answer and
  reasoning, eager/indexed construction took 5.781/5.809 microseconds.
  At 64 KiB each the figures were 8.287/5.575 and at 512 KiB each
  273.880/4.883. The benchmark excludes transport and requested text reads.
- The pure exception-disabled shape driver freed all 2,166,175 allocations
  with zero Memcheck errors. The installed tool round passed under Memcheck
  with 2,664 bytes definite, zero indirect and 1,264 possible in 23
  contexts. The private native SSE process restored both settled turns
  with 240 bytes definite in three pydantic_core allocation stacks, zero
  indirect and 1,216 possible. Both integrated checks exited 99.

## Replay member presence on the sealed owner — `1da95c4b`

A Python membership query with an exact string key reaches the selected
native canonical or source object. It preserves the difference between an
absent key and a present null or false value. The lookup reads neither
the field value nor the other replay member. NUL and Unicode key tests,
missing-source refusals, legacy-image selection and the four actual shape
images cover the boundary after host shutdown.

- Release/minimal and 41 CTest cases passed. The four pytest batches passed
  2,984/2 skipped, 2,822/11 skipped, 1,833/44 skipped and 1,624/52 skipped
  (9,263 passed, 109 skipped). The architecture checks passed 21 tests and
  mypy checked 102 files. The installed wheel passed 41 targeted tests
  and both three-turn cross-backend restarts.
- A fresh replay view was tested for an absent compact marker and a present
  message key, using seven alternating CPU-affined samples after warmup.
  With 32 B of answer content, full materialization/native lookup took
  3.932/1.531 microseconds. At 64 KiB that was 282.683/1.856, and at
  512 KiB 1,187.112/1.015. These timings exclude network and generation.
- Unsuppressed standalone Memcheck freed all 2,166,187 allocations with
  zero errors. All four installed shape checks passed under Memcheck,
  reporting 240 bytes definite, zero indirect and 1,696 possible (exit
  99). A private native process completed two local SSE turns, restored
  both from its checkpoint and reported 240 bytes definite, zero indirect,
  1,216 possible and three errors (exit 99).

## Accepted response through the scheduled presentation — `8bc86657`

A real default-profile tool round handed its sealed assistant response to
the native Accept operation. The FF launch carried the pin to the scheduled
channel write. Typed and JSON readers agreed for empty, redacted, Unicode
and embedded-NUL output. A stale draft produced an explicit failure before
an Invoke or Reply could launch.

- Release and minimal native builds passed, alongside all 41 CTest cases.
  The four pytest batches passed 2,984/2 skipped, 2,823/11 skipped,
  1,833/44 skipped and 1,624/52 skipped (9,264 passed, 109 skipped).
  Architecture checks passed 21 tests and mypy checked 102 files.
- The installed wheel passed 69 targeted tests and three-turn restarts in
  both backend orders. All 13 demo scenario/shape pairs matched Python's
  observable behavior. The separate loopback SSE run recovered identical
  six-turn message histories on native and Python.
- The generated turn and resident phase models passed conformance and TLC.
  Both direct Memcheck drivers freed every allocation, 355 in the resident
  and 2,166,209 in the shape driver. The unsuppressed private SSE process
  settled two turns and reported 160 bytes definite, zero indirect and
  1,296 possible. The integrated pytest presentation run passed three
  scenarios and reported 2,664 bytes definite, zero indirect and 1,264
  possible. Both integrated Memcheck runs reported errors.
- Instrumenting a tool call followed by an answer exposed a remaining
  compatibility route on the second request. It carried the owner's
  `preferred_model_id` hint. The next change addresses this boundary.

## Native follow-up after a real tool — `42296ffc`

The previous preferred model is a routing hint consumed before encoding.
With the hint admitted, the real OpenAI Completion tool round returns two
native Accept receipts. The second request carries the addressed tool
result and the selected model. Its complete provider payload matched the
compatibility encoder after normalizing the two private runtime paths
and the independently generated snapshot names. The referenced snapshot
files were compared byte for byte.

The terminal index computes the nonblank-answer fact over text parts
while recording their byte extents. The typed observation carries the
fact with its existing response pin. Computing response mode after a
tool does not open the answer in Python. Coverage includes old and
malformed observations, empty or redacted parts, multisegment Unicode
whitespace and embedded NUL. An exhaustive scalar check reproduced the
29 whitespace code points recognized by the reference interpreter.

- Release and minimal builds passed, alongside 41 CTest cases, 21
  architecture tests and mypy on 102 files. The fresh observable matrix
  matched on all 13 pairs. The installed wheel passed 72 targeted tests
  and both three-turn cross-backend restarts. A further 39 native tool
  driver cases passed with the separately built test executable. The
  initial wheel harness looked for that executable inside the package.
- A private native and a private Python SSE process recovered identical
  six-turn histories. The native and portable follow-up payload comparison
  used a real decorated tool returning over 100,000 characters.
- Unsuppressed Memcheck freed all allocations in both standalone drivers
  (355 resident, 2,167,559 shape) with zero errors. The installed real
  tool tests passed twice under Memcheck, which reported 2,664 definite,
  zero indirect and 1,264 possible bytes (exit 99). The definite stacks
  sum to 64 bytes in the loader, 240 in pydantic_core and 2,360 in
  cryptography. The separate private SSE process settled two turns and
  reported 240 bytes definite in pydantic_core, zero indirect and 1,216
  possible (exit 99).
- The final development revision passed all four regression batches,
  2,984/2 skipped, 2,823/11 skipped, 1,833/44 skipped and 1,624/52
  skipped (9,264 passed, 109 skipped).

## Channel envelope transfer and the tool Facade — `98515c72`

The resident moves an accepted envelope into the owner inbox. Its synchronous
duplicate check retains the original identity claim through FF admission and
can erase that claim directly if capacity is refused. The process entry still
uses asyncio and the resident still owns a dedicated libuv thread.

The tool Facade receives the addressed call name and a detached Python argument
object directly from the sealed C++ part. Tests compare it with the previous
JSON reader for the four model shapes, and cover wrong identity, missing
position, repeated reads after external mutation, and the old native image
contract. Forced finalization uses the sealed answer classification.

- Release/minimal builds, all 41 CTest cases and the resident verifier passed,
  including the concurrent-ingress/stop corpus, ASan, UBSan and TSan. The
  compiler warns that TSan does not instrument `atomic_thread_fence`.
  The four architecture suites passed 21 tests. The standalone native
  resident reported zero Memcheck errors and freed its allocations.
- Two focused pytest runs passed 40 and 34 tests respectively, with overlap.
  They exercised real scheduled tool calls, projection acceptance and refusal,
  interjection delivery authority, and the live bridge.
- Nine alternating samples of 50 reads each compared the previous native
  JSON dump/Python parse with direct typed argument transfer. On the same
  sealed Anthropic response, a nested 120-byte argument took 3.96/0.66 µs
  per read and a 229,388-byte Unicode argument took 390.22/93.15 µs.
  Both paths returned equal values. These measurements isolate argument
  extraction before the tool runs.
- The two real follow-up cases and four shape cases also passed under
  unsuppressed Memcheck. The integrated process reported 2,664 bytes
  definite, zero indirect and 1,264 possible (exit 99).
- The four full regression batches for this revision subsequently passed
  9,264 tests with 109 skipped.

## Foreground resident and direct channel ingress

The native wheel built from `11ea3521` runs the resident libuv loop on the
foreground thread. Independent private roots exercised both three-process
restart orders. Each restored three settled turns. Tracing `uv_run` in the
three native launches recorded a call on the process main TID in every launch.
Auxiliary services also use libuv on other threads. Six loopback SSE turns
produced equal ordered L1 content in the native and portable processes.

The native owner accepted standard endpoint ingress directly. Tests exercised
full admission retaining the exact compiled payload, a worker callback carried
across endpoint replacement, custom provider polling and a real control event
with the user queue full. Two cross-channel messages arriving during the first
tool call formed one user message in order. The final reply kept the original
channel binding. The integration tests wait for both the status reply and
owner quiescence before claiming maintenance. A quiet snapshot can precede
an accepted event reaching the consumer.

`live/check_foreground_shutdown.py` uses a private HTTP server and recovery
socket. After the client received a partial delta, SIGTERM saved an interrupted
turn containing just the user message in each backend. Native joined while the
server still held the connection. The portable SDK needed the peer to close
after Pal withdrew its listening socket. Holding the HTTP headers instead
produced an uncertain native submission extent, an interrupted user turn and
exit status 1. No off-owner destruction appeared in either native shutdown.

Release and minimal builds passed, along with 41 CTest cases and the resident
verifier's standalone, ASan, UBSan, TSan and rejected-construction checks.
GCC warns that TSan does not instrument `atomic_thread_fence`. The generated
foreground phase and handoff models passed TLC. The early-join mutant produced
its expected counterexample. The turn program suite produced all 13 expected
model reports. The combined channel, foreground, owner and architecture tests
passed 246 cases, and mypy checked 102 files. The installed wheel passed
253 integration/endpoint tests with the source-controlled formal fixture
available in the harness working directory.

Unsuppressed Memcheck freed all 355 allocations in the standalone resident
and reported zero errors. The installed two-turn loopback SSE process reported
240 bytes definitely lost in three pydantic_core stacks, zero indirect and
1,216 possible bytes (exit 99).
Both real decorated tool round cases passed under Memcheck. The integrated
test process reported 2,664 bytes definite (64 in the loader, 240 in
pydantic_core, 2,360 in cryptography), zero indirect and 1,264 possible
bytes, with exit 99. The observable corpus matched on all 13 scenario/wire
pairs, including interruption, transport loss, restart and long history.

A separate loopback series ran four private processes in Python, native,
native, Python order with 15 measured requests per process after warmup.
All four wrote equal 16-turn histories. The pooled median reply latency was
75.3 ms for Python and 74.4 ms for native. Per-run p95 was 97.2/99.3 ms for
Python and 83.3/77.9 ms for native. The two Python runs used 1.02/1.01 s
of resident CPU across the measured interval, and the two native runs used
0.64/0.61 s. Mean warmed idle PSS was 181.8/158.8 MiB (Python/native).
The measurements include checkpointing, loopback HTTP and local channel
delivery. They exclude client and sidecar memory.

The four final regression batches passed 3,107/1 skipped, 2,711/12,
1,833/44 and 1,624/52 respectively (9,275 passed, 109 skipped). The
original core-a run caught the premature maintenance assertion. The
corrected host/owner suite passed 20 consecutive runs before the whole
core-a batch was rerun.

## Native interjection publication

The installed native wheel from `c9de7aec` exercised two ordinary channel
inputs during a real decorated tool invocation. The next loopback request
contained one merged user message. The encrypted journal retained both
source texts in order after rollback to the portable reader. The test made
the Python merge path fail if called. Both three-process restart orders
restored three settled turns. A separate SSE comparison recovered the same
six-turn history from both backends. All 13 observable corpus pairs matched.

The L1 contract tests compared text, multipart/artifact input, source tracking
on/off, embedded NUL, escaped IDs, DEL and non-BMP Unicode with the portable
assembler. They checked single and batched identities and changed-content
refusals. An exact retry after the clock advanced kept the initial revision.
Observer rejection before publication left L1 intact. An observer failing
after publication produced a distinct error and an idempotent retry. A
separate cancellation check retained the prefix receipt after four caller
cancellations and recorded a cancelled secondary delivery independently.

- The release and minimal builds passed. All 41 CTest cases passed, including
  the exception-disabled table driver. That driver checked abort, malformed
  UTF-8 in a later member and replay after publication. UBSan completed
  without a diagnostic. The existing generated publication, CAS and closure
  rollback models passed TLC, and six negative controls produced their
  expected counterexamples.
- Focused source and installed runs passed 118 and 83 cases respectively.
  Architecture tests passed 21 cases, and mypy checked 102 source files.
- In unsuppressed Memcheck the standalone table driver freed every block and
  reported zero errors. The installed interjection/tool/checkpoint case
  passed. Its process reported 2,424 bytes definite (64 in the loader,
  240 in pydantic_core, 2,120 in cryptography), zero indirect and 1,504
  possible, exit 99. A separate two-turn private native SSE process reported
  240 bytes definite in pydantic_core, zero indirect and 1,216 possible,
  exit 99.

`history/benchmark_interjection.py` alternated both paths on identical
fresh native tables using 1,024-byte text members and checked the full
result after each timing. Across 61 samples, median merge-and-publication
time in microseconds for Python assembly and native assembly was 43.81/15.35
for one member, 181.78/46.51 for four and 1,099.30/264.29 for 32.
These measurements cover formation and L1 publication. They exclude
transport, tool execution and disk checkpoint time.

The four full regression batches passed 9,281 tests with 109 skips.
The core batches passed 3,113 and 2,711 cases, and the Bunshin batches
passed 1,833 and 1,624. After the final Python local-variable rename,
the real interjection follow-up test passed again and mypy accepted
all 102 checked files.

## Native opening admission

An installed wheel from `6a366b6a` ran the real channel, decorated tool,
interjection, provider follow-up and encrypted checkpoint test. The test
rejects calls to the old opening constructor for the actual user input.
Both native-first and Python-first three-process restart orders recovered
all three settled turns. A separate private six-request loopback SSE run
produced identical ordered journal content from both backends.

The opening tests compare empty turns, raw text, authored text and
multipart/artifact inputs, with and without tracking. They cover existing
metadata, semantic kind, timestamps, effort updates, revision zero,
repeated active identities and closed identities. Instrumentation refuses
whole-record reads, full-turn JSON and plain-message serialization on the
native path. References can refuse an append before publication. An
observer failure after publication retains the new record and tracking.
Retrying either successfully published case preserves its single message.

The exception-disabled driver exercised abort, two simultaneous detached
candidates, stale publication, active replay and malformed input.
Release and minimal builds succeeded and 41 CTest cases passed. UBSan
completed without diagnostics. The generated TurnPublication relation
matched, the phase, CAS and closure rollback models passed TLC, and all six
negative controls produced their expected counterexamples. The installed
table, real HTTP and Bunshin memory suites passed 115 tests. The observable
corpus projection matched for all 13 scenario/wire pairs. Each strict
internal trace comparison still reported a structural difference.

Unsuppressed Memcheck reported zero errors and zero live blocks for the
standalone table driver. In the installed tool round the test passed and
Memcheck exited 99 with 2,544 bytes definitely lost (2,240 in cryptography,
240 in pydantic_core and 64 in the loader), zero indirect and 1,384
possible bytes. A process-wide clean Memcheck result remains outstanding.

A separate probe of the same installed two-generation tool round recorded
one opening admission in Open and three active retries in Preflight. Python
built the turn prompt three times in Preflight and twice in Generate.
Preflight and Generate have different submission and scoped-instruction
semantics. These counts identify a remaining boundary for the migration.

The four full batches at `6a366b6a` passed 9,291 tests with 109 skips
(core 3,123 and 2,711, Bunshin 1,833 and 1,624). The installed architecture
checks passed 21 tests. Mypy accepted 102 source files.

After the full batches finished, `history/benchmark_opening.py` alternated
both admission paths on identical native tables for 101 samples per input.
The measured work includes typed-boundary conversion and L1 publication.
A rich input adds one artifact reference. All final records compared equal.

| Input | First, Python µs | First, native µs | Retry, Python µs | Retry, native µs |
| --- | ---: | ---: | ---: | ---: |
| 1 KiB plain | 44.26 | 20.70 | 28.29 | 1.41 |
| 1 KiB rich | 50.43 | 38.33 | 33.00 | 1.46 |
| 64 KiB plain | 171.48 | 66.90 | 165.24 | 1.58 |
| 64 KiB rich | 180.82 | 161.16 | 173.50 | 1.81 |

A subsequent 12-request private loopback SSE run recorded Python/native
settled PSS of 194,977/169,434 KiB, resident CPU time of 0.67/0.41 s and
median client latency of 55.36/72.22 ms (p95 71.64/81.68 ms). Both
recovered histories matched. These are measurements of the full resident
configurations in one sequential run. The previous installed Release
extension from `c9de7aec` had 2,939,448 bytes of ELF .text and the new
extension had 2,955,064 bytes with the same compiler and Release flags.

## History-owned preamble in budget and wire admission

The installed wheel from `3d54d25a` exercised two real streamed requests
and a portable checkpoint restore. Both wire synchronizations used the
same frozen instruction receipt. Every native recipe observed at budget
measurement sent the table's raw batch handle with an empty instruction
JSON list. R remained a separate native batch. Both private three-process
restart orders restored three settled turns, and six loopback SSE requests
produced equal ordered L1 histories. The 13-case observable corpus matched
on every scenario/wire pair. The strict trace comparison still differed
on internal operations.

Parity tests compared native budget receipts with compatibility input for
plain instructions, local metadata, effort metadata and extension-defined
metadata. They checked source-tuple identity, old batch lifetime after epoch
replacement, and missing wire eligibility for unknown metadata. The
exception-disabled driver checked the actual sanitized and unsanitized
messages, pointer reuse across record mutation, rejection of stale epoch
tokens and reads through a detached pin after turnover.

Release and minimal builds succeeded, 41 CTest cases passed and the table
driver passed UBSan. The generated publication relation matched and the
phase, CAS and closure rollback models passed TLC with six expected mutant
counterexamples. Focused source checks passed 115 tests and mypy accepted
102 checked files. Unsuppressed Memcheck reported zero errors and zero
live blocks in the standalone table driver. The installed two-turn real
HTTP test passed under Memcheck. Its process reported 2,664 bytes definite
(2,360 in cryptography, 240 in pydantic_core, 64 in the loader), zero
indirect and 1,264 possible bytes, with exit status 99.

In an installed decorated-tool and interjection run, instrumentation
counted four budget encodes and one model request encode of the same
nonempty tool definition tuple. Its 19 definitions occupied 40,991 bytes
as compact JSON. This identifies a remaining recurring serialization
of the process-lifetime execution surface.

All four regression batches at the tested revision passed 9,295 tests with
109 skips (core 3,123 and 2,715, Bunshin 1,833 and 1,624). The installed
wheel passed all 130 focused cases. Mixed installations also passed the
real two-turn/restore case in both directions with the preceding release
wheel from `6a366b6a`.

After the batches finished, `history/benchmark_frozen_preamble.py` alternated
the compatibility and pinned paths for 101 warm samples on the same native
model host, comparing budget receipts, left count and right content. Median
budget-plus-left time fell from 58.28 to 40.19 µs for a 1 KiB preamble and
from 360.33 to 45.37 µs for 64 KiB. The payload included local metadata.
A separate unchanged-context plan with two candidates and 101 samples on
the previous/current installed wheels took 21.73/22.38 µs at 1 KiB,
25.04/23.13 µs at 64 KiB and 62.84/26.88 µs at 1 MiB. Each invocation
preserved the opening revision of the context plan and its instructions.

In the subsequent 12-request private SSE run, Python/native settled PSS was
195,551/171,114 KiB, resident CPU time 0.68/0.42 s, and median client latency
55.56/72.00 ms (p95 80.63/79.65 ms). Ordered recovered histories matched.
These process-level figures compare complete backends in one sequential run.
The resident extension's Release ELF .text grew from 2,955,064 to 2,965,560
bytes.

## Native tool definitions and interjection follow-up

The installed wheel from `0a9783e9` ran a real decorated tool with two
intervening channel messages. Both submissions used an active native R
batch and the same frozen tool batch. The loopback server received exactly
the Python codec's complete HTTP bodies for both rounds. The second body
contained the merged interjection, and the reopened checkpoint retained both
ordered sources. The admission probe before the projection change observed
seven history-feature decisions naming `interjection_sources`. The same
workload after the change recorded 25 direct decisions. Across its nine
budget and model envelope encodes, all 19 definitions stayed out of the
Python JSON encoder.

Additional cases measured the pinned, equal inline, replaced and disabled
tool sets against Python estimates. Usage-boundary reuse worked in both
directions for equal pinned and inline definitions. A conflicting explicit
schema and a malformed frozen function produced failures. Four native shapes
emitted the Python codec's expected requests with a sealed schema. The same
four cases passed using the preceding release's shape images loaded by the
new host. Mixed Python/extension pairs with the previous wheel passed the
two-turn and interjection round trips in both directions.

The release and minimal builds succeeded. All 41 native CTest cases passed
and the table driver passed UBSan. The existing publication, CAS and closure
rollback models passed TLC with the generated relation and six expected
mutation counterexamples. The 13-scenario observable corpus matched in every
case. Strict internal traces differed in all 13. Each private three-process
restart order restored three settled turns. Domain mypy passed for 102 files.
The release resident extension's ELF text grew from 2,965,560 to 2,969,528
bytes. Instruction-cache counters were unavailable on this host.

With Memcheck's default suppressions disabled, a standalone pinned
surface/budget/request probe freed all 6,853 allocations, and the table
driver freed all 333,194 allocations. Both reported zero errors. The
installed tool/interjection/startup/shutdown test passed under the same
setting. Process Memcheck exited 99 with 2,544 bytes definitely lost
(2,240 in cryptography, 240 in pydantic_core, 64 in the dynamic loader),
zero indirect and 1,384 possible bytes. All 22 reported errors were leak
records. The process-wide leak check remains open.

The four full regression batches passed 9,296 tests with 109 skips
(core 3,124 and 2,715, Bunshin 1,833 and 1,624). The installed focused
suite passed 123 tests. The minimal image passed its five surface cases
and skipped the model-host-only case.

After the batches, an installed-wheel probe reused the real 19-tool
surface with an empty message body. The inline and pinned model envelopes
were 41,297 and 308 bytes. Eleven alternating samples of 21 operations
gave median per-operation Python request-encoding times of 454.5 and
4.2 µs. The corresponding complete native budget calls took 874.0 and
18.4 µs and returned equal estimates. Provider wire payloads still contain
the full schemas. These timings isolate the host boundary.

A separate 12-request loopback SSE run produced equal ordered L1 content.
Python/native settled PSS was 195,614/170,947 KiB and resident CPU time was
0.67/0.35 s. Median client latency was 54.55/67.70 ms and p95 was
81.11/72.20 ms. These process metrics cover the resident in one sequential
run and exclude its sidecars.

## Bounded FF admission and direct channel envelopes

Logic revision `e1a40eff` fixes a reproducible false-full result. With two
user slots and a barrier holding the first input at the FF-to-ready
handoff, the preceding revision rejected a distinct second input. The
exception-disabled driver now accepts the second, rejects a third as full,
and recognizes a duplicate. The channel regression checks accepted inputs
create no outer source envelope and a refused input retains identity and
FIFO order through the source queue.

The installed real decorated-tool/interjection case checked the original
three channel envelopes, both provider bodies, opening reply authority and
the two ordered interjection sources in reopened history. New Python with
the previous extension and previous Python with the new extension each
passed the interjection scenario. Both private three-process restart
orders restored three settled turns. All 13 external observable cases
matched the Python reference. Strict internal traces differed in all 13.

Release and minimal builds succeeded. All 41 CTest cases passed. The
resident developer and verifier suites passed, including sanitizers and
negative compile probes. TSan reported its instrumentation limitation on
atomic fences. Domain mypy passed for 102 files. The installed focused
regression set passed 307 tests. ResidentPhase, both foreground models
and both turn-program models passed TLC. The turn-program/foreground
mutations produced nine expected counterexamples. All eight scheduling
cases, including their five expected counterexamples, passed. The bounded
handoff itself was exercised by the deterministic C++ driver.

With default suppressions disabled, standalone Memcheck freed all 382
allocations and reported zero errors. The installed real turn passed under
the same setting. Process Memcheck exited with 23 definite loss records
totalling 2,664 bytes. Allocation stacks accounted for 2,360 bytes in
cryptography, 240 in pydantic_core and 64 in the loader. An isolated
interpreter importing those dependencies reproduced the same 2,600
cryptography/pydantic_core bytes across 22 blocks. The full process had
zero indirect losses, 1,264 possible bytes and no memory-access errors.
The process-wide leak gate remains open.

A producer-side allocation counter around 1,000 accepted UUID-length IDs
observed 4,000 allocations in the previous revision and 3,000 in the new
one. The probe counted only the submitting thread. With a normalized
envelope and an immediately accepting callback, three installed-wheel
runs of ChannelRuntime.emit gave median sample times of 3.40–3.46 µs
before and 0.41–0.42 µs after. Each run used eleven measured samples of
5,000 calls following warm-up. This isolates the Python channel handoff.
The resident extension ELF text grew from 2,969,528 to 2,970,616 bytes.

The four full regression batches passed 9,297 tests with 109 skips
(core 3,125 and 2,715, Bunshin 1,833 and 1,624). No live service was
restarted during acceptance.

At exact capacity the old allocation timing probe intermittently received
the same false-full result as the handoff regression. Repeating with 16
spare user slots produced 12 alternating measured samples after warm-up.
Median producer submission time per user was 421 ns before and 361 ns
after, with the same 4,000 and 3,000 allocation counts.

An installed-wheel run of 12 loopback SSE requests after the regression
batches reproduced equal ordered L1 history. Python/native settled
resident PSS was 195,447/171,056 KiB and resident CPU was 0.68/0.35 s.
Median client latency was 57.37/68.28 ms and p95 was 73.90/71.97 ms.
The sample covers one sequential run of each backend and excludes sidecar
memory. Hardware instruction-cache counters were unavailable.

## Registered interjection bodies, routes and history publication

Revision `12231e0a` moved the normalized body of an input posted during
an active chat into native ownership. A weak reference to the original
Python message expired while the FF FIFO still held its input. Releasing
the barrier opened the next chat through the real resident. Both text
and artifact-bearing cases restored the original event and IR IDs, embedded
NUL, metadata, correlation, timestamp and opening binding. A duplicate
failed to acquire a second route. A stale opening left the input available.

The real decorated-tool loopback cases exercised two registered inputs, a
registered/legacy mixture, a multipart input with Unicode metadata, and a
history observer requiring portable publication. The hot cases forbade a
Python read of a registered body. Every follow-up provider request matched
the Python codec and the checkpoint retained the ordered sources. The
detached snapshot survived teardown, prepared a one-member prefix on a
matching turn and refused a different turn or an oversized count. Separate
malformed input probes observed a schema failure with the L1 token intact.

The exception-disabled release and minimal builds succeeded. All 41 CTest
cases passed. The resident developer and sanitizer/verifier suites passed.
TSan reported its existing atomic-fence instrumentation limitation. Domain
mypy passed for 102 files. The Jacquard checks compared generated
relations and TLC passed seven models covering foreground, turn program,
publication, CAS and rollback. Their 15 mutants produced the expected
counterexamples. All 13 external scenarios matched Python, with differences
in the 13 strict internal traces. Both three-process restart orders restored
three settled turns. Mixed Python/extension pairs from this and the
preceding wheel passed the real interjection round in both directions.
The installed focused suite passed 154 tests.

Standalone unsuppressed Memcheck reported zero errors and zero bytes at
exit for the resident driver, the history table driver and a 1,000-input
registered-body handoff using the standard allocator. An independent
producer allocation counter observed 2,000 allocations for 1,000
already-authored pins. Its custom new/delete replacements conflict with
Memcheck interposition, so the standard-allocator execution repeated the
same workload for the memory-access check. The installed multipart
tool/interjection test passed under Memcheck. The full process exited 99
with 2,584 bytes definitely lost (2,280 in cryptography, 240 in
pydantic_core, 64 in the loader), zero indirect loss, 1,344 possible
bytes and no memory-access errors. The process-wide leak gate is open.
The release resident extension ELF text grew from 2,970,616 to 2,988,920
bytes. Hardware instruction-cache counters were unavailable.

An additional installed multipart run used distinct reply sessions for
both interjections. Each secondary session received its own admission
notice in FIFO order, and only the opening session received the model's
answer. A separate one-slot probe refused 20 retries of a second message,
kept one route and released the refused Python body when its caller did.

The exact revision passed 9,302 tests with 109 skips across the four full
batches (core 3,128 and 2,717, Bunshin 1,833 and 1,624). An isolated
interpreter importing cryptography and pydantic_core without starting Pal
also reported definite losses in both dependency stacks.

A private FF barrier held 128 distinct, approximately 128 KiB user texts
in a busy chat. Three fresh resident processes per case measured PSS growth
from immediately before submission to after the queued inputs settled.
For ASCII payloads the median was 16,687 KiB with the preceding wheel and
16,691 KiB with this wheel. With one supplementary Unicode character at
the end of each otherwise ASCII text, the median was 65,967 versus
17,471 KiB. Median times to author and submit all 128 messages were
6.54/7.54 ms for ASCII and 23.47/17.15 ms for mixed text, old/new.
This measures a held queue on CPython 3.13. It excludes sidecars and does
not predict savings for ordinary short messages.

A separate installed-wheel probe captured a real two-member prefix and
compared newly authored inline L1 publication with publication from the
captured native values. Across 120 alternating pairs, median publication
was 14.69/13.58 µs for text and 36.17/17.89 µs for multipart. Creating
the two ingress pins separately took 2.30 and 18.58 µs respectively. Both
publication paths produced the same L1 record. The measured cost moved
to admission for multipart input.

After the batches, 12 private loopback SSE requests yielded equal ordered
L1 history. Python/native settled resident PSS was 195,596/170,876 KiB
and resident CPU was 0.68/0.35 s. Client median latency was 55.50/67.92 ms
and p95 was 77.11/76.56 ms in this sequential run.

## Registered opening bodies and preflight

Revision `d320e5b7` admits a pending channel body at the native L1 table by
its event ID. The actual FF fixture exercised both idle and queued admission.
The original Python IR was collectible while the input was held. Explicit
opening-event reads preserved the authored semantic kind, embedded NUL,
Unicode, artifact part, message ID, timestamp, correlation and reply binding.
A failed deferred read could be retried. Copy, dataclass replacement and
pickle preserved the resolved envelope.

Native and portable L1 matched for plain and multipart input with tracking
on and off and an effort update attached. A foreign handle produced a stale
receipt before first publication and on active replay. The existing token
and value survived refusal. A real private loopback tool round forbade
Python materialization at opening, preflight and interjection. That check
initially caught a redundant preflight opening. The final implementation
consults the current history owner before requesting the original body.

The exception-disabled release and minimal builds succeeded. All 41 CTest
cases passed. The resident developer and verifier suites passed, including
the generated phase checks. TSan emitted its atomic-fence instrumentation
warning. Mypy passed for 102 domain files. Generated-relation checks and
TLC passed for the seven existing foreground, turn and publication models.
Their 15 mutants produced the expected counterexamples. The state diagrams
were unchanged. All 13 external scenario projections matched, with distinct
internal traces. The archived wheel passed 124 installed integration tests.
Mixed previous/current Python and extension versions both completed the
multipart tool round. Each private restart sequence recovered three settled
turns in order across Python and native processes.

Unsuppressed Memcheck on the standalone resident and L1 drivers reported
zero errors and zero bytes at exit. The installed multipart tool/SSE run
passed its behavior test. Memcheck returned 99 for 2,664 definitely lost bytes
in 23 blocks, zero indirectly lost bytes and no invalid memory accesses.
The stacks identify 2,600 bytes in the cryptography and pydantic-core imports,
also observed with the same interpreter importing just those packages. The
remaining 64 bytes originated in glibc loader scope resizing. The release
extension ELF text measured 2,992,376 bytes, up 3,456 bytes. Hardware I-cache
counters were unavailable on this host.

A separate read-count probe located remaining effort-policy overhead. With
the matching pin on the newest of 256 settled native turns, each containing
4 KiB of user text, the current Python lookup decoded all 256 records
(1,111,469 serialized characters) to return the pin. This path is exercised
when resolving model effort. An owner-local metadata lookup could preserve
route-alias and compact-epoch policy without reconstructing message bodies.

The exact revision passed all four regression batches with 9,309 passes
and 109 skips. After the batches, 120 alternating pairs compared opening
from an already registered body with restoring that body through Python
and submitting it to the same native table. Both produced equal records.

| Opening body | Restore and publish (µs) | Publish from handle (µs) | Prior intake and pin (µs) |
| --- | ---: | ---: | ---: |
| 128 B text | 25.39 | 12.66 | 8.92 |
| 16 KiB text | 34.43 | 20.92 | 9.67 |
| 128 B text plus artifact and suffix | 48.45 | 19.12 | 20.39 |
| 16 KiB text plus artifact and suffix | 89.70 | 23.66 | 48.62 |

Times are medians. The intake column measures authoring and registration
separately. The publication measurements start with a registered body,
as in the queued-input case. Previously an idle input could enter L1
directly from its original Python object.

Twelve private sequential loopback SSE requests on each backend produced
equal ordered L1 history. Python/native settled resident PSS was
195,700/168,958 KiB and CPU was 0.67/0.34 seconds. Client median latency
was 56.58/67.55 ms and p95 was 71.56/73.20 ms. This single run measures
the resident process and excludes sidecar memory.

## Native history effort and admission

The native wheel built from `dc9710c4` passed 161 installed tests spanning
the history table, endpoint identity, effort updates, the live bridge, SSE
and the process host. The Python oracle and native owner produced identical
opening messages, pins and replay behavior across endpoint aliases, visible
updates, stale epochs and disabled settings. Invalid prior epoch metadata
returned a schema error before publication. A stale detached publication
could be retried against the surviving history. In the installed two-turn
SSE run the native table admitted both effort settings. The two mixed
previous/current wheel pairings also completed an opening and restore.
Private Python/native/Python and native/Python/native restarts each recovered
three settled turns.

All 41 CTest cases, both exception-disabled builds, the developer tests,
the resident verifier and the 102-file domain type check passed. Seven
existing TLC models passed and all 15 mutants produced their expected
counterexamples. The 13 scenario projections matched externally observable
results. Their internal trace files differed. TSan emitted the existing
atomic-fence instrumentation warning.

Both standalone drivers freed all allocations under unsuppressed Memcheck.
Two installed SSE, tool and checkpoint behavior tests passed under Memcheck.
The process returned 99 with 2,664 bytes definitely lost in 23 allocations,
zero indirectly lost bytes and 1,264 bytes possibly lost. The third-party
import-only run reproduced 2,600 definite bytes in 22 allocations. The
additional 64-byte allocation came from glibc's loader during Python import.
No invalid reads or writes were reported. The release extension's ELF text
grew from 2,992,376 to 3,015,288 bytes. Hardware I-cache counters were
unavailable.

All four regression batches completed with 9,321 passes and 109 skips.
After the batches, separate processes loaded the previous and current
installed images. Each history contained settled turns with 4 KiB of user
text per turn and a matching low-effort pin on the newest turn. Each
measurement used four warmups and 23 timed samples. The opening operation
prepared a high-effort update on the same history, then discarded the
reservation outside the timer. A final publication on each image verified
the low root, effective high setting and authored high-effort update.

| Settled turns | Operation | Previous median (µs) | Current median (µs) |
| ---: | --- | ---: | ---: |
| 8 | Read newest pin | 191.94 | 3.50 |
| 8 | Prove retained update absent | 192.44 | 1.10 |
| 8 | Prepare opening with changed effort | 238.15 | 7.77 |
| 256 | Read newest pin | 6,079.52 | 3.44 |
| 256 | Prove retained update absent | 6,131.47 | 1.90 |
| 256 | Prepare opening with changed effort | 6,165.93 | 7.55 |

At 256 turns each previous operation decoded 256 records totalling
1,111,487 serialized characters. The new operations decoded zero records
in Python. A separate instrumented two-turn loopback run observed two
opening-policy calls, four generation-side calls to resolve pinned thinking
levels and one legacy dated-preamble lookup. That fixture made zero calls
to the portable opening planner.

Twelve sequential private loopback SSE turns per backend produced matching
ordered histories. Settled resident PSS measured 195,562 KiB for Python and
171,091 KiB for native. Resident CPU was 0.67 and 0.33 seconds respectively.
Client median latency was 54.65 and 64.32 ms, and p95 was 74.13 and
66.75 ms. These single-run measurements exclude sidecar memory.

## Active generation metadata, scoped reminders and shutdown

The native L1 receipt provides effort presence and runtime-source visibility.
In a restored two-turn SSE session, both preflights and both generations
selected the same effective root with full active metadata reads forbidden.
Ten portable/native cases compared active settings, endpoint aliases,
alternate-route lookup, compaction epochs with and without retained updates,
unsupported roots and missing pins. A retained snapshot could still read its
original immutable metadata after table destruction. A stale generation query
returned the typed stale error before consulting the changed record.

A separate Anthropic scoped-instruction fixture exercised preflight, first
commit and repeat. Before scoped publication, the first commit read 1,463
serialized bytes of active metadata in Python and submitted 1,438 bytes of
unchanged prompt state. The native append now passes the same fixture with
all full metadata reads forbidden. The portable and native runs produced equal
request messages, persisted instruction payload and revision at all three
steps. A conflicting message ID and a stale revision preserved the prior
published turn. A missing state and an existing state with extension fields
both matched portable publication.

The resident verifier on the preceding kernel reported two libuv loop
allocations and two internal reallocations totalling 1,280 bytes under
LeakSanitizer. During view publication, a stop could arrive after the
reduction tested for shutdown work and before its separate test for closing
the FF executor. A deterministic test stopped the resident at that point
and checked timer closure at I/O service shutdown. It failed on the preceding
kernel. The fix uses a single stop observation and the existing FF stop tick.
Loop-close errors now contribute to the final drain verdict.

On the final implementation (`3978da1e`), the full resident verifier passed
and the ASan/UBSan concurrency corpus completed 20 additional runs with leak
detection enabled. The anchored stop interleaving passed in the independent
exception-disabled driver. Unsuppressed Memcheck on that driver and on the
L1 detached-publication driver reported zero errors and no remaining heap
blocks. Seven existing TLC models passed and their 15 mutants produced the
expected counterexamples. The timer/service close ordering is covered by the
native regression test. The 41 CTest cases, optional minimal build, developer
corpus, 249-file compact format check and 102-file domain type check passed.
The existing TSan atomic-fence instrumentation warning was still present.
All 13 external scenario projections matched their Python reference. Their
internal trace files differed.

The wheel archived from the same commit passed 195 installed history, model,
compaction and host checks. Both previous/current Python/extension pairings
completed the loopback session. Python/native/Python and native/Python/native
private restart sequences each recovered three settled turns. Three installed
tests covering SSE effort, multipart interjection, checkpoint and first scoped
commit passed under unsuppressed Memcheck. The integrated process returned 99
with 2,664 definite bytes, zero indirect bytes and 1,264 possible bytes.
Allocation stacks account for 2,360 bytes in cryptography, 240 in pydantic-core
and 64 in glibc loader scope resizing. Importing just the two third-party
packages on the same interpreter reproduced the 2,600 definite bytes. No
invalid reads or writes were reported. The resident release extension's ELF
text increased by 22,016 bytes to 3,037,304 bytes. No hardware I-cache
measurement was available.

All four full regression batches passed with 9,334 passes and 109 skips.
After those jobs finished, separate processes loaded the preceding and
final wheels. Each sample published a new record revision outside the timer,
then measured active record acquisition, root effort selection and legacy
instruction-source detection. A second call reused the cached record view.
The table gives medians from 80 samples after five warmups. The metadata
column counts only complete serialized metadata sent at record acquisition.

| Stable system text | Prior / current metadata bytes | Prior / current fresh view (µs) | Prior / current cached view (µs) |
| --- | ---: | ---: | ---: |
| 0 B | 147 / 0 | 17.86 / 10.66 | 6.34 / 3.94 |
| 1,024 B | 1,420 / 0 | 31.32 / 12.48 | 6.84 / 4.13 |
| 16,384 B | 16,780 / 0 | 69.43 / 14.02 | 6.92 / 4.26 |
| 131,072 B | 131,468 / 0 | 324.77 / 18.58 | 7.36 / 4.53 |

In a separate twelve-turn private loopback SSE workload, the two backends
produced equal ordered L1 histories. Python/native settled resident PSS was
195,675/171,204 KiB. Resident CPU was 0.68/0.32 seconds.
Client median latency was 55.24/63.98 ms and p95 was 74.51/68.03 ms.
The reported memory excludes sidecars. These are single-run measurements.

A remaining compatibility read occurs when a resident epoch lacks a frozen
preamble and prompt assembly checks for a pre-upgrade dated preamble. In an
installed 256-turn fixture with 4 KiB user messages and no date pin, this
lookup decoded all 256 records (1,111,844 serialized characters) to return
the empty result. The earlier two-turn instrumented run observed this lookup
only on the first preamble assembly.

## Legacy prefix selection at the L1 owner

The native wheel archived from `0a0a2eae` exercises the first resident
prompt after restore, plus explicit compatibility reads of dated instructions.
The portable and native planners selected the same newest matching nonempty
prefix and published equal turns and preambles. Neither whole-turn reads nor
Python materialization of the selected canonical instructions was allowed in
the native preparation test. Sparse historical payloads went through the
previous semantic decoder. A stale choice and malformed epoch produced typed
failures. An aborted replacement preserved the visible choice. A committed
replacement, restore, compact cancellation and compact installation each
produced the expected visible selection or miss. The ordinary two-turn SSE
check on this image also forbids the last full active-record read that had
been permitted for date discovery.

The archived wheel passed 208 installed integration and history checks.
Previous and current Python/native pairings both completed a private two-turn
session, and each private Python/native restart sequence recovered three
settled turns. The 41 CTest cases, minimal and exception-disabled release
builds, 102-file domain type check, resident developer and verifier suites and
249-file compact format check passed. Seven existing TLC models passed with
the expected 15 mutant counterexamples. All 13 external scenario projections
matched their Python oracle, while the internal trace files differed.

The standalone L1 and resident drivers freed all allocations under unsuppressed
Memcheck. Three installed tests covering restored legacy instructions, SSE
and multipart interjections passed their behavior assertions under Memcheck.
The integrated process exited 99 for 2,664 definitely lost bytes, zero
indirect bytes and 1,264 possible bytes. Definite allocations were 2,360
bytes in cryptography, 240 in pydantic-core and 64 in glibc loader scope
resizing. There were no invalid reads or writes. The installed ELF text
increased by 9,280 bytes to 3,046,584 bytes. No hardware I-cache measurement
was available.

A separate installed compact probe promoted one settled turn, retained 256
settled turns on R and committed a new seed. Commit decoded one 352-character
seed during encoding validation. Afterwards, the Python conversation
timestamp cleanup reconstructed 257 records (1,158,684 serialized characters)
to prune its turn and message ID collections, even with both collections
empty. This cost belongs to post-commit tracking and is separate from date
discovery and native checkpoint writing.

The four full regression batches finished with 9,337 passes and 109 skips.
Separate processes then loaded the previous and current installed images.
Each history held 4 KiB of user text per turn. The hit case placed the only
matching date pin in the oldest turn. The timing measures prefix selection
at prompt assembly, taking the median of 30 samples after five warmups.
The new positive result is a checked source token. Conversion to an explicit
compatibility tuple was checked for equality outside the timed interval.

| Settled turns | Selection | Previous median (µs) | Current median (µs) | Full Python records decoded, previous/current |
| ---: | --- | ---: | ---: | ---: |
| 8 | Absent | 180.89 | 1.16 | 8/0 |
| 8 | Oldest matches | 199.75 | 2.17 | 8/0 |
| 256 | Absent | 5,921.55 | 1.18 | 256/0 |
| 256 | Oldest matches | 5,913.53 | 2.72 | 256/0 |

Twelve sequential private loopback SSE turns per backend produced equal
ordered history. Python/native settled resident PSS measured 195,795/171,189
KiB and resident CPU was 0.68/0.32 seconds. Client median latency was
56.48/63.97 ms and p95 was 77.08/68.15 ms. These single-run measurements
exclude sidecar memory.

## Conversation tracking during compact and restore

The installed Python 3.13 Linux wheel was built from development commit
`91b2599a`. The comparison image was the previous installed wheel from
`0a0a2eae`. Both used the native history table and compact cut owner.

An instrumented service committed a new summary after freezing one settled
turn and adding 256 settled turns to R. Each user message contained 4 KiB of
ASCII. The prior timestamp cleanup decoded 257 full records containing
1,158,684 serialized characters. The new cleanup decoded zero. This held
with an empty cache and with timestamps for all 257 turns plus a stale
message ID. Both versions kept the exact same 256 timestamp pairs. The
separate 352-character decode on both images checked that encoding the new
seed was lossless. Its caller was the facade encoder.

Restoring a snapshot of 257 turns with a one-turn frozen prefix and a
tracked final turn gave the following counts. The probes counted full
Python record decodes and distinguished encoding validation from table
reads by caller.

| Restore phase | Previous table reads | Current table reads |
| --- | ---: | ---: |
| Prepare the replacement history and repair its cut | 512 | 1 |
| Install the replacement | 514 | 0 |

Both versions separately performed 257 encode/decode equivalence checks
when admitting the restored Python records. The persisted cut and tracking
IDs matched. Focused tests also exercised same-ID messages in different
turns, a visible draft, an empty tracked turn, foreign owners, older native
table bindings, failed post-commit cleanup, and replay.

The installed integration suite passed 172 tests. Private processes restored
three settled turns in both Python/native/Python and native/Python/native
order. Pairing new Python with the previous extension and the previous Python
with the new extension passed both real-HTTP restore cases in each direction.
All 13 external demo traces matched their Python oracle. All 41 CTest cases,
the resident developer and verifier suites, the contract type check and the
compact format check passed. Seven existing TLC models passed and their 15
mutants produced the expected counterexamples. Membership is a read of the
existing published round and introduces no new transitions.

Unsuppressed Memcheck on both standalone resident and L1 table drivers
reported zero errors and freed every block. Three installed tests passed
their assertions under Memcheck, including real SSE, multipart interjection
and compact tracking. The integrated process exited 99 with 2,544 definitely
lost bytes, zero indirectly lost bytes, and 1,384 possibly lost bytes.
Definite-loss stacks accounted for 2,240 bytes in cryptography, 240 in
pydantic-core and 64 in the dynamic loader. No invalid reads or writes
were reported. ELF text grew by 8,960 bytes to 3,055,544. Hardware I-cache
effects were not measured.

The final logic passed all four pytest batches with 9,341 passes and 109
skips. The minimal extension build also advertised the new capability as disabled.

The local `history/benchmark_compact_tracking.py` benchmark used normal turn
admission, streaming and settlement. It promoted the first turn and retained
256 turns on R, each with a 4 KiB user message and an assistant reply. Each
sample used a fresh history. The table reports the median of 15 calls to
`compact_left` after one warmup. Setup and post-commit assertions are
outside the timed interval.

| Conversation tracking | Previous native (ms) | Current native (ms) | Previous Python (ms) | Current Python (ms) |
| --- | ---: | ---: | ---: | ---: |
| Disabled | 9.263 | 0.445 | 0.682 | 0.565 |
| Enabled for all turns | 9.418 | 0.627 | 0.714 | 0.796 |

The Python fallback took longer with dense tracking on this workload.
The native path eliminated the previous record round trip in both cases.

A separate 12-turn loopback SSE run produced identical ordered histories.
Python/native resident PSS settled at 195,749/168,926 KiB with resident CPU
of 0.68/0.31 seconds. Median client latency was 56.06/64.22 ms and p95 was
71.40/68.79 ms. These single-run metrics exclude sidecars.

## Compact reference queries and snapshot attachment

Development commit `625a3ea5` added native result and artifact ID queries.
Commit `dcc16be3` added the initial snapshot ownership transfer. A separate
Python 3.13 Linux installation loaded the Python facade and extension from
a wheel built from the latter commit.

The execution-level B06 paging test ran with the native history owner. The
previous image requested two full history views and decoded seven records
(6,171 serialized characters) while calculating the result set before and
after compact. The new image issued two result queries, returned three IDs
in total, and retired only the left-side page. In the R08 attachment test the
previous queries requested two full history views and decoded five records
(3,398 characters). The new result lookup returned no IDs and the artifact
lookup returned one. Its file remained available after the cleanup tick and
reopening the artifact database. Neither case requested a full history view
for either ID query.

A separate test attached a native snapshot ledger to an existing native
history of 256 settled turns containing 4 KiB of user text each. One message
referenced a real snapshot file. Prior attachment decoded every turn twice
(512 records, 2,221,706 serialized characters). In the new image initial
validation and transfer required no full record decodes. Rebinding the same
history issued no further reads. Finishing delivery preserved the file and
unbinding removed it. Dedicated tests also covered replacing an assistant
draft carrying snapshot metadata, normalization of a single legacy record,
and rejection and retry when the table epoch changed during validation.

A seeded comparison generated 240 histories with mixed tracking fields,
snapshot metadata, Unicode whitespace and embedded NULs. The Python and native
owners agreed on every ordered result tuple, artifact set, normalized snapshot
reference and expected error. Of the 240 result lookups, 57 raised TypeError.
Of the snapshot lookups, 56 raised KeyError and 89 raised TypeError. The
exception messages also matched.

All 41 native CTest cases passed. Sixteen TLC models covering compact runs,
turn publication and execution, snapshot ownership and capture passed. The
35 mutants produced the expected counterexamples. Contract type checking,
generated-relation inventory, compact format and the minimal extension
capability check passed. All 13 external demo scenarios matched the Python
oracle. Private resident restarts in both backend orders recovered the same
three settled turns. Old/new facade and extension combinations passed the
real HTTP restore, paging and artifact tests.

Both standalone drivers freed every block under Memcheck. Four installed
tests passed their behavioral assertions under unsuppressed Memcheck.
The integrated process exited 99 with 2,664 definitely lost bytes, zero
indirectly lost bytes and 1,264 possibly lost bytes. Definite-loss stacks
accounted for 2,360 bytes in cryptography, 240 in pydantic-core and 64 in
the dynamic loader. There were no invalid reads or writes. The installed
extension's ELF text grew by 33,024 bytes to 3,088,568 across the two
changes. Hardware I-cache effects were not measured.

On the final installed image, opening a compact run over 256 frozen turns
still read all 256 records (1,155,766 serialized characters) into Python to
construct the left snapshot, before model source selection. This is a
separate operation from the reference queries and first snapshot attachment.

Callgrind separately simulated a 32 KiB, eight-way L1 instruction cache with
64-byte lines. After a warmup query, collection covered three pairs of result
and artifact lookups on 256 settled turns with references in every eighth
turn. The three routes produced the same 33 result and 32 artifact IDs.

| Single-threaded query route | Executed instructions | Simulated L1 instruction misses |
| --- | ---: | ---: |
| Native history via full Python views | 955,840,940 | 7,139,612 |
| Python history and Python queries | 15,258,230 | 11,519 |
| Native history with native reference queries | 445,553 | 2,761 |

The counts cover the selected query region, including the Python callers.
They exclude history construction, model transport and the rest of the turn.

The final four pytest batches completed with 9,348 passes and 109 skips.
The installed focused suite passed 194 tests. In a timing run after the
batches finished, each history contained 256 settled turns with 4 KiB of
user text per turn. Each pair of queries read the result IDs and the sorted
artifact IDs. In the sparse case every eighth turn included an artifact
and a tool result with another 1 KiB of output. The full-view comparison
used the same native image with the portable reader over its history. The
table gives medians of 20 samples after warmup.

| Workload | Native via full views (µs) | Python history (µs) | Native query (µs) |
| --- | ---: | ---: | ---: |
| No references | 16,388.9 | 203.8 | 2.7 |
| Sparse references | 19,386.5 | 238.1 | 11.4 |

The first-attachment benchmark measured 15 fresh histories and scopes per
configuration. Each native snapshot ledger acquired one file held by one
of the 256 turns. With native history the median dropped from 13.180 ms
in the previous installed image to 0.152 ms. With Python history the
previous/current medians were 0.619/0.626 ms. File creation, verification
and unbinding were outside the measured interval.

Twelve private loopback SSE turns again produced identical ordered history.
The Python/native resident used 195,819/171,348 KiB settled PSS and
0.66/0.31 seconds of CPU. Client median latency was 55.86/64.04 ms and
p95 was 75.36/72.19 ms. These single-run metrics exclude the sidecars.

## Frozen text source at compact admission

The regression opens a run at an intra-turn cut, extends R, resets the
session and reads the original message IDs, revision, metadata and body
on an archive thread. Other cases compare the public digest with the
portable implementation across quotes, backslashes, ASCII controls and
Unicode identifiers. They exercise a held Python view, rich metadata,
summary refusal and successful retry. The compact and turn publication
TLC suites checked six positive models and produced ten expected mutant
counterexamples. No state transition changed in this slice.

With 256 settled turns, 4 KiB of user text and one short assistant reply
per turn, the previous installed native image decoded 256 Python records
and transferred 1,155,766 serialized characters at admission. The frozen
text source decoded zero records while opening the run and reading its
512 ordered IDs. Reading a full semantic transcript subsequently requests
the bodies. Both installed restart sequences recovered all three turns
in separate private runtime roots.

The exact wheel built from `ae893161` passed 186 installed integration and
architecture tests. The C++ suite passed all 41 CTests. The new Python
facade with the previous extension passed 14 shared tests and skipped ten
cases requiring the new feature. The previous facade with the new image
passed all 14 shared tests. Both standalone native drivers freed every
heap block under unsuppressed Valgrind. The installed loopback HTTP,
restore and frozen-source tests passed 15 cases under Memcheck. The
process exited 99 with 2,664 bytes definitely lost in 23 blocks and
zero bytes indirectly lost, matching the prior process total.

The installed resident extension's ELF text section grew from 3,088,568
to 3,105,848 bytes. Single-threaded Callgrind collected only opening one
compact run and reading the ordered message IDs on the plain text workload.

| Implementation | Executed instructions | Simulated L1 instruction misses |
| --- | ---: | ---: |
| Previous native image | 199,974,257 | 1,514,949 |
| Python history | 65,224,389 | 440,481 |
| Native frozen text receipt | 53,541,252 | 45,701 |

A local benchmark measured opening the run and reading its message IDs.
Each configuration used five warmups and 21 timed opens. The mixed case
changed one of the 256 turns to contain Chinese text and assistant message
metadata. All three implementations returned the same digest and ordered
IDs for each workload.

| Workload | Previous native median | Python median | Current native median |
| --- | ---: | ---: | ---: |
| Plain text | 10.70 ms | 2.25 ms | 1.81 ms |
| One mixed turn | 10.62 ms | 2.25 ms | 11.49 ms |

On the plain sample, the first open increased Linux process PSS by 1,776 KiB
with the previous native image, 60 KiB with Python history and 276 KiB with
the native text receipt. These single-process deltas measure the admission
step on this host. The mixed sample still decoded all 256 records and its
native median increased by 0.87 ms. The current selection attempts the
native spelling before requesting the portable view. The reference
transcript probe measured another 256 decoded records and 1,155,766
characters when semantic capture requested the plain source bodies.

The history cut and turn program suites separately checked six positive
models and produced eleven expected mutant counterexamples.

On the final development build, the four full pytest batches completed
with 9,358 passes and 109 skips. The contract type check covered 102
source files and the compact format check covered 250 native files.

## Mixed compact capture with sparse legacy digests

The source in `22cd6518` was packaged in a clean checkout and installed
into a private directory. The portable/native comparison matched the
public stamp, IDs, replay binding, semantic transcript, committed seed
and retained right tail. A second probe exercised all 1,112,064 Unicode
scalar values in 272 turns with nested metadata. It matched the portable
stamp while full-turn and individual Python IR decoding were forbidden.
Regressions cover a cut inside an active turn, live Python object identity,
post-reset reads, malformed digest refusal, foreign completion and retry.

The following medians include opening the run and reading its ordered
message IDs. Each independent process built 256 settled turns with 4 KiB
of user text per turn and measured 21 opens after five warmups. The mixed
case replaced one user text with Chinese and added integer metadata to its
assistant reply. The replay case attached one Responses envelope. The
borrow case held one original Python record. All three implementations
produced the same stamp and ordered IDs on each workload.

| Workload | Previous native (ms) | Python (ms) | Current native (ms) | Current full turn decodes | Current individual message decodes |
| --- | ---: | ---: | ---: | ---: | ---: |
| Plain text | 1.774 | 2.273 | 1.381 | 0 | 0 |
| Chinese and metadata | 11.480 | 2.282 | 1.379 | 0 | 0 |
| One replay envelope | 11.498 | 2.292 | 1.451 | 0 | 1 |
| One held turn | 10.545 | 2.286 | 1.410 | 0 | 0 |

On the mixed workload first-open process PSS increased by 1,814 KiB
with the previous native image, 90 KiB with Python and 374 KiB with this
image. On plain text the previous and current native increments were
276 and 340 KiB. These are single-process differences on the test host.
The installed extension's ELF text section grew from 3,105,848 to
3,127,416 bytes. In the mixed workload's open-and-read region, Callgrind
reported the following counts.

| Implementation | Executed instructions | Simulated L1 instruction misses |
| --- | ---: | ---: |
| Previous native | 225,915,073 | 1,544,322 |
| Python | 65,567,188 | 473,063 |
| Current native | 48,245,452 | 36,187 |

The Debian Python 3.13 native build passed 9,362 pytest cases across all
four batches with 109 skips, 41 CTests and 190 tests against the installed
wheel. The old facade with the new image passed all 24 shared compact
tests. The new facade with the old image passed 24 and skipped four cases
requiring the new contract. Both private restart sequences recovered
three turns. The native cut, publication, turn program and compact TLC
suites verified 12 positive models and 21 expected mutant counterexamples.
The CI core and memory TLC groups passed 13 positive and 28 negative cases.

Both standalone drivers freed every heap block under unsuppressed
Valgrind. The integrated process passed the 19 HTTP/restore and frozen
source tests and exited 99 under Memcheck, reporting 2,664 bytes definitely
lost in 23 blocks and zero bytes indirectly lost. This matches the prior
integrated total.

A second local Debian run used CPython 3.12.16 and the regular CI batch
commands in an isolated checkout. The portable runtime passed 8,610 tests
with 844 skips across the four batches. The contract mypy check, 21
architecture tests, formal inventory and both CI TLC groups passed. The
separately built 3.12 native wheel passed 41 focused tests, the exhaustive
Unicode digest comparison and the compact service differential. The macOS
matrix was not run locally.

## Frozen compact references and pinned anchor requests

The local Debian comparison used native history from `0a421045`, the
portable history store, and the native compact path at `0fffc99e`. Both
benchmarks used 256 settled turns with a 4 KiB user message per turn.
Timings are median process CPU milliseconds over 15 samples following
three warmups. The freeze itself and provider latency are outside the
timed regions.

| Timed operation | Previous native | Portable Python | Current native |
| --- | ---: | ---: | ---: |
| Snapshot capture and native-window candidate using an immediate local provider result | 12.288 | 3.453 | 0.055 |
| Retain an anchor, prove coverage, capture the snapshot, append the summary instruction and construct a repair request | 23.509 | 2.800 | 0.869 |

The candidate had one retained snapshot reference. Previous native and
portable capture each built 256 Python turn transcripts per candidate.
Current native capture built zero. The median first-candidate process
PSS increase over five fresh processes was 1,640 KiB for previous native,
328 KiB for portable and 196 KiB for current native. The anchor workload
had one new settled message after the anchor and one excluded R message.
The previous native path decoded the anchor prefix in every sample.
The current path decoded it in zero samples.

Callgrind's fourth anchor sample reported 265,987,801 instructions and
2,257,605 simulated L1 instruction misses on the previous native path,
versus 6,469,798 and 33,778 on the current path. The Python 3.13 native
extension's ELF text grew from 3,127,416 to 3,135,800 bytes.

The replay regression runs cache anchor retention, native settled
selection, scope checks, ordinary compact and repair request assembly,
native route admission and the Responses shape with a forbidden Python
anchor reader. The two staged requests use the same native left token.
A loopback HTTP run compared both received POST bodies with the portable
codec and consumed both terminal responses. Separate regressions cover
cuts inside an active batch, scope expiration, duplicate result references,
public transcripts after retirement, and a right-side message reusing an
ID inside the frozen cut. The canonical compact test changes live left
content after capture and verifies the frozen source, exact successor and
stale install fence on both storage backends.

Under unsuppressed Memcheck both standalone drivers freed every heap
block. The nine compact-focused tests passed with 240 bytes definitely
lost in three blocks. All three allocation stacks passed through
pydantic_core initialization. Importing pydantic_core alone reproduced
the same total. The real HTTP/restore and frozen history
integration passed all 23 tests and reported 2,664 bytes definitely lost
in 23 blocks, with zero indirectly lost, matching the prior integrated
total. Both Python test processes returned Memcheck exit code 99.

Both Linux test matrices ran on an isolated checkout of `0fffc99e`. The
Python 3.12 CI commands passed 8,616 tests with 849 skips. Python 3.13
with the native drivers and model images passed 9,366 with 99 skips.
Both collected 9,465 cases. The separately installed Python 3.12 wheel
passed all 147 frozen span, turn table and checkpoint policy tests. The
102-file mypy check, 21 architecture checks, formal inventory and 41
native CTests passed. Core and memory TLC checked 13 positive models,
28 expected mutant counterexamples and six witnesses. The native history
cut, publication, compact-run and turn-program suites checked 12 positive
models and 21 expected mutant counterexamples. The macOS matrix was not
run locally.

## Frozen input for canonical and semantic compact

The history owner projects a detached cut for Responses count, evidence and
compact operations. A fully bound Responses request skips the generation
anchor lookup. Tests cover a partial-turn cut followed by a live replacement,
a right-side message reusing a left identity, frozen and current preambles,
scope expiration, semantic and opaque continuity seeds, and raw metadata
after the original owner retires. An unanchored semantic request appends its
policy instruction only when the direct route admits the full cut. A
guarded hot-only request still needs its anchor.

On the local Debian x86-64 build, a loopback Responses service received the
same requests as the portable codec and produced the same window, usage
and successor evidence. Both full-turn reads and native batch compatibility
reads were forbidden during the native attempt. A separate real HTTP
Completion run accepted a semantic checkpoint with both readers forbidden.
The complete POST payload matched the independent Python encoder.

On 256 turns with one 4 KiB user body and one short assistant answer per
turn, median process CPU for request preparation after capture was 7.883 ms for
the Python projector and 0.202 ms for the native projector. Both operated
on the same native storage configuration. Each result used 17 interleaved
timed samples after warm-up, with a fresh cut for each sample. One isolated
Callgrind sample per projector recorded 135,063,148 vs 2,054,011 instructions
and 931,107 vs 11,047 simulated L1 instruction-cache misses.

With 256 user bodies of 64 KiB each, median additional retained process PSS
across three fresh Linux processes was 16,725 KiB for Python and 16,541 KiB
for native. Each process already held the frozen source before the sample.
The native shape input still owns a contiguous batch. These measurements
cover local preparation and its retained memory only.

Unsuppressed Memcheck reported zero errors and all blocks freed for both
the exception-disabled turn-table driver (including projection after owner
reset) and the resident driver. Frozen-history and loopback compact tests
had 240 bytes definitely lost in three blocks, reproduced by importing
pydantic_core alone. The separate real HTTP and portable-restore test had
2,544 bytes definitely lost in 22 blocks, with allocation stacks in
pydantic_core, cryptography and the dynamic loader. All of these integration
runs reported zero indirectly lost bytes.

Both local Debian matrices used the final production code at `72fdb916`.
Python 3.13 with native drivers and shape modules passed 9,370 cases
and skipped 99. Portable Python 3.12 passed 8,616 and skipped 853.
The Python 3.12 native wheel passed 129 focused cases. An older 3.12
image with the new facade passed 75 cases and skipped the three that
require the new capability. All 41 CTests passed after adding the native
driver check at `0d406c55`. The 102-file contract type check, 21
architecture checks and formal inventory passed. TLC verified five compact
and cut models and produced all six expected mutant counterexamples.
These runs covered Linux x86-64. macOS was not exercised locally.

## Detached compact ranges and Responses evidence reuse

The detached input now pins checked subranges of sealed message batches.
Unchanged messages share their underlying history storage. Logical reads
and budgeting preserve local metadata. Wire normalization creates an owned
replacement for each affected message. A cached projection keeps its latest
prefix and sealed wire chunks until replacement or endpoint teardown.
Measurements of input preparation below exclude those later wire allocations.

On Debian x86-64, the following command exercised the Python projector on
the same native history store as the native projector. Each process
captured a new cut per sample and timed only source preparation. Run once
per projector using the installed model-enabled Python interpreter.

```sh
python experiments/native_core/history/benchmark_compact_input.py --projector python
python experiments/native_core/history/benchmark_compact_input.py --projector native
```

For 256 turns with one 4 KiB user message and one brief assistant reply,
17 warm samples gave median process CPU of 9.860 ms for Python and
0.089 ms for native. In a separate interleaved run with a fresh projector
per sample the medians were 13.373 and 0.409 ms. A single Callgrind
sample per backend recorded 135,189,608 vs 668,827 instructions and
927,408 vs 4,294 simulated L1 instruction-cache misses. The installed
Python 3.12 IR shared library's GNU size text column grew from 315,908
to 320,265 bytes and the Responses image from 436,698 to 451,166 bytes
relative to the prior native wheel.

With `--body-bytes 65536 --samples 1`, three fresh processes per
configuration gave these median additional retained PSS values. Each
process already held the frozen 16 MiB of user text before preparation.

| User message metadata | Python projector | Native projector |
| --- | ---: | ---: |
| Empty | 16,724 KiB | 36 KiB |
| Local conversation timestamp on every user message (`--local-metadata`) | 16,756 KiB | 16,398 KiB |

All four shape modules passed loopback POST comparison with independent
Python encoders after the source history owner reset. Each request included
a captured preamble, two history ranges and a separately authored suffix.
A 1 MiB, 512-message host fixture produced equal wire sizes between flat
and segmented preparations. Seven warm repeated preparations across the
four shapes had per-shape median process CPU between 0.150 and 0.190 ms.
This measurement ends at the staged request and excludes HTTP transfer.
The flat and segmented native budgets both reported 264,327 tokens.
The second segmented measurement prepared zero stable messages.

Responses count, compact and evidence can share one compact projection. A
declared effort update remains visible to evidence even when the compact
schema omits the update from transmitted bytes. An invalid effort still
refuses evidence if a later valid update follows it. Cold evidence prepares
the frozen wire bytes for subsequent operations. Three paired Python 3.12
process runs measured the previous segmented implementation at 5.396–9.524 ms
for evidence followed by staging a compact request. The shared projection
took 4.045–4.438 ms. Each figure is the median of 15 fresh input pins on
the 1 MiB fixture. Request staging accounted for 0.103–0.125 ms of the
shared path. Evidence alone on a fresh pin became more expensive.

Model ABI 14 rejects the previous wheel's shape image before preparation.
Both standalone Memcheck drivers released all allocations and reported
zero errors. In unsuppressed real HTTP tests, compact/evidence reported
240 bytes definitely lost and the resident tool round reported 2,664 bytes.
Importing pydantic_core and using cryptography AES-GCM reproduced 240 and
2,360 bytes respectively. The remaining 64 bytes in the integrated tool
round came from the dynamic loader's resize_scopes. Both HTTP runs
reported zero indirect loss and no invalid memory access.

TLC and Jacquard relation checks passed for history cut, compact run and
model registry. The suites checked 34 positive models and produced all
92 expected mutant counterexamples. This change adds no lifecycle transitions.

The eight isolated local batches exercised production commit `0964e5a1`.
Python 3.13 with native drivers passed 9,374 test bodies and skipped 99.
One registry teardown returned busy after the receiver observed a terminal
refusal. The FF lane signalled before returning its admission credit.
Portable Python 3.12 passed 8,616 and skipped 857. All 41 CTests, 21
architecture checks, the 102-file mypy contract check and formal inventory
passed. The installed Python 3.12 native wheel passed 116 focused tests
and skipped eight Responses-only cases on other shapes. The current Python
facade with the previous complete native image passed 33 history and model
host checks. All local results here are for Linux x86-64.

## Publishing terminal execution gate refusals

A native core-a regression run exposed an ordering gap between the socket
refusal and the lane's capacity accounting. The receiver could observe a
withdrawn mount, immediately close the gate, and get a spurious busy
receipt. The gate owner now detaches the notice, retires the ticket and
returns the reserved credit before sending the refusal. A live grant still
makes close return busy. The driver checks the publication boundary
directly and closes immediately after receiving a stale-mount refusal.
A repetition of the async double-cancellation regression with a new gate
each time closed cleanly in all 1,000 iterations.

The existing Jacquard ticket relation supplies the transitions used in
the extended TLC safety model. The model separates retirement, credit
return and externally visible refusal. Permitting notification before
credit return yields a counterexample to `QuiescentOnRefusal`. Across the
execution gate and registry suites seven safety models passed and all nine
expected mutants produced counterexamples. The exception-disabled gate
driver freed every allocation under unsuppressed Memcheck.

All eight isolated Linux batches passed on the repaired production revision
`16617589`. The native Python 3.13 matrix passed 9,374 and skipped 99.
The portable Python 3.12 matrix passed 8,616 and skipped 857. The installed
3.12 native wheel passed 146 focused tests with eight shape-specific skips.
All 41 CTests, the contract and architecture checks, and formal inventory
passed. In a single unsuppressed Memcheck run the real HTTP restore, tool
round and cancelled registry binding tests all passed. The process reported
the same 2,664 bytes of definite loss and zero indirect loss described above.

## Frozen wire bytes and independent history ownership

On Linux x86-64, four real shape images uploaded two 100,000-byte messages
and a short suffix to a loopback server. The second request supplied a new
detached input wrapper over the same ordered ranges. The receiver observed
identical request bodies. The driver measured reuse by the identities of
immutable chunks submitted to libcurl.

| Shape | Request bytes | Reused bytes | Newly sealed bytes on second request |
| --- | ---: | ---: | ---: |
| OpenAI Responses | 200,758 | 200,142 | 616 |
| OpenAI Completions | 200,644 | 200,087 | 557 |
| Anthropic Messages | 200,611 | 200,078 | 533 |
| Gemini Interactions | 200,677 | 200,121 | 556 |

Separate regression cases changed the range offset, reordered ranges and
replaced a backing batch while preserving IDs and lengths. Every posted
payload matched the independent Python encoder. The old wrapper and backing
batch could expire while the shape still held its cache. Unsuppressed
Memcheck found zero errors and zero bytes in use at exit in all four
loopback driver processes and the standalone budget driver.

A settled record with changed conversation metadata received a fresh history
token while retaining its model batch and registered L token. A cold read
after collection of the Python view recovered the new timestamp. Changes to
the body, declared effort or visibility invalidated the old projection. The
owner may compare message contents on replacement. The shape's warm check
uses the input identity or its ordered range keys. A detached compact cut
that filters local metadata still allocates normalized messages on its cold
path. The 16 MiB cold-path result above remains a separate optimization.

The registry formal suite verified 29 safety models and detected all 87
expected mutants. Inheriting changed wire data violated `CacheExact`.

All 41 CTests, the 102-file contract check, 21 architecture tests and formal
inventory passed locally. The installed Python 3.12 wheel passed all 124
history/frozen span tests. All 28 loopback cases passed using the native
driver build, and the current host also passed four ordinary loopbacks with
the preceding ABI 14 shape images. In the installed wheel the GNU size text
column for the Responses image increased by 4,804 bytes and the resident
extension by 5,077 bytes. The IR library text size was unchanged.

Three integrated Python HTTP restore, tool and cancellation tests passed
under unsuppressed Memcheck. That process reported the existing 2,664 bytes
of definite loss in pydantic_core, cryptography and the dynamic loader,
and zero indirect loss.

All eight isolated local regression batches passed for production revision
`fcfdbf3c`. The Python 3.13 native matrix passed 9,378 tests and skipped
99. The Python 3.12 portable matrix passed 8,616 and skipped 861.

## Sharing compact message bodies across metadata views

On Linux x86-64 the raw compact input and the model input now share one
immutable index of message ranges. Filtering local metadata allocates a
view receipt. The native driver checks identical addresses for the original
parts, replay and retained metadata values, distinct range identity for the
two metadata selections, and reuse when another model view selects the same
ranges. History capture in this test uses the metadata-capable stamp reader.

Three fresh Python 3.12 processes per configuration held 256 user messages
of 65,536 bytes each and 256 short assistant replies. Every user message
had a conversation timestamp. The fixture used the installed wheels before
and after this change. The retained PSS column is the median increment
immediately after the first preparation. CPU is the median across processes
of each process's three timed preparations after warmup. Both measures
exclude source capture and HTTP.

| Projector | First retained PSS | Preparation CPU |
| --- | ---: | ---: |
| Previous native (ABI 14) | 16,504 KiB | 4.971 ms |
| Native metadata view (ABI 15) | 27 KiB | 0.222 ms |
| Python reference on current wheel | 16,840 KiB | 55.824 ms |

An additional paired Callgrind sample used 256 user bodies of 4,096 bytes
each. Simulated instruction counts dropped from 1,618,187 to 622,378 and
simulated L1 instruction misses from 3,873 to 3,703. The GNU size text
column grew by 7,199 bytes in the installed IR library and 3,076 in the
Responses image. It shrank by 297 bytes in the resident extension.

HTTP requests from all four shape images matched independent Python encoders
after resetting the history owner. Raw and model selections over identical
backing ranges cannot alias. A raw request with unsupported metadata was
refused before HTTP and the next model request reused its valid wire chunks.
A model selection containing an unknown policy also refused. ABI 15 refused
an actual ABI 14 endpoint image before preparation. The installed wheel
regression run passed 176 tests, including the history, shape and ABI cases.
Native loopback driver binaries in that run came from the matching driver build.

Under unsuppressed Memcheck the native history driver and each of the four
HTTP driver processes freed all allocations and reported zero errors. All
four integrated Python compact loopback tests passed. That process reported
240 bytes definitely lost in pydantic_core and zero indirect loss. The 41
CTests, 102-file contract check, 21 architecture tests and formal inventory
passed. History cut, compact run and model registry verified 34 positive
models and detected all 93 expected mutants. No new lifecycle was introduced.

The next-request side of compact still materializes R. On the installed
wheel, eight new settled turns after the cut (16 messages, 512 KiB of user
text) caused eight Python turn reads and produced a 16-message successor
tuple. The source L stayed pinned. Native compact also inserts the continuity
seed into a Python message list before counting the successor.

All eight isolated local batches passed on the production change
`c04f3d6c`. Native Python 3.13 passed 9,382 and skipped 99. Portable
Python 3.12 passed 8,616 and skipped 865. The native history driver used
the corrected stamp fixture in `1c113851`. The additional resident HTTP
tool, portable restore and cancellation cases all passed under Memcheck.
That process reported the existing 2,664 bytes of definite loss and zero
indirect loss.

## Native compact successor and source wire reuse

Development revisions `d9bd027b`, `46dac8d7` and `22ee4e00` pin FF to
`eedb15cf081ad10570c7ae20da86d9d848deaf67`, project R from the physical
history cut and retain the source wire chunks across successor inspection.
The model ABI remains 15. The shape, resident extension and IR library were
rebuilt together from this checkout on Linux x86-64. A Linux link-time
allocation fault made the FF controller refuse a snapshot operation. The
caller received an allocation failure with no file submission, then used
the same lane successfully.

The successor pins the current preamble and the visible right suffix.
Seeding after all leading system/developer messages can split one existing
range. Tests cover empty, front, middle and end insertion, duplicate IDs,
scoped/excluded messages, table retirement, a foreign cut and a malformed
window. A plugin artifact on either side opens only that side for exposure.
The Responses loopback forbids Python turn reads and lazy body
materialization while checking the old runtime's request payloads, billing
evidence, opaque output and final count. A standalone driver measured bytes
sealed by the shape after source Count, a different successor inspection and
a second source inspection. The old shape resealed the source. The new
shape sealed zero additional bytes in the second source inspection.

Two CPython 3.12 installed wheels were compared using eight settled R turns
and the same synthetic seed. The measurement covers request preparation and
seed insertion. CPU is the median of 17 warm samples. PSS is the extra
memory retained by the first live pending and seeded pair on this host.

| User text in R | Old hybrid CPU / extra PSS | New native CPU / extra PSS | Python turn reads, old → new |
| --- | --- | --- | --- |
| 512 KiB | 1.673 ms / 744 KiB | 0.035 ms / 160 KiB | 8 → 0 |
| 16 MiB | 51.759 ms / 14,720 KiB | 0.036 ms / 96 KiB | 8 → 0 |

With a portable history owner already holding Python message objects, this
same local operation took 0.035 ms and 0.024 ms respectively. The hybrid
comparison measures the cost of crossing the owner boundary. A separate
loopback with 512 KiB in R verified all four HTTP payloads against the
portable reference on each run. Median elapsed time across three fresh
processes was 33.7 ms on the previous wheel and 22.8 ms on the new wheel.
The loopback includes local HTTP and a fixture server returning fixed token
counts. It excludes model inference and external network latency.

The CPython 3.12 wheel's resident extension, IR library and Responses image
have 3,179,640, 247,349 and 368,581 bytes of ELF `.text` respectively.
The previous sizes were 3,163,128, 242,165 and 367,397. The changes include
the FF update. No hardware I-cache counter was measured.

The old ABI-15 wheel with the new Python facade passed 49 focused cases
with 12 skips, including four cases requiring the new successor capability.
The final installed wheel passed 55 focused cases with eight shape-specific
skips. Both mixed native/plugin ownership cases passed. All 41 CTests passed with the normal short test
socket directory. A long temporary directory on the first clean build
exceeded the Unix socket path limit in the bootstrap test. The 102-file
contract check, 21 architecture cases and formal inventory passed. The
history-cut, compact-run and model-registry suites verified 34 positive
models and detected 93 expected mutants. All eight isolated local pytest
batches passed on the production revision `22ee4e00`. Native CPython 3.13
passed 9,386 with 99 skips. Portable CPython 3.12 passed 8,616 with 869 skips.
The two additional artifact cases in `17f54fb4` passed against the same
binaries from both the checkout and the installed wheel.

Memcheck reported all allocations freed and zero errors in the native
history, injected snapshot and real Responses Count/Compact drivers. Five
Python-integrated successor and loopback cases passed with 240 bytes of
definite loss in pydantic_core. Three resident tool, portable restore and
cancellation cases passed with 2,600 bytes of definite loss in pydantic_core
and cryptography. Both processes had zero indirect loss.

A JSON-boundary trace on the direct loopback still finds one Python parse of
the provider's compact output in `NativeModelHost._compact_proposal` and
one serialization of the opaque output when inserting the new seed.
`CompactionCandidate.as_entry` also requests the full replay mapping when
preparing an L2 entry. These are independent of R materialization.

## Keeping the Compact response native through successor counting

Development revision `ff560ab6` carries the validated Responses output
from model receipt to final successor Count in a detached native handle.
The Python envelope carries the covered-prefix, effort and token evidence.
Both the synchronous Portal result and the polled result expose the same
output contract. New Python also accepts the previous image's serialized
result. The shape ABI is still 15.

A loopback with independent portable request assembly compared all HTTP
payloads, final input count, usage, transformation diagnostics and replay
contents. The native frozen route ran with Python body and history reads
set to fail. This caught an eager mapping expansion when adding the final
token bound. Updating just the marker removed that read. A separate trace
of this fixture recorded one Python parse of the synthetic opaque value on
explicit L2 export, and none in proposal receipt or successor insertion.
The compatibility half still serialized its own requests. An explicit L2
entry has independent mutable lists and dictionaries. Another case retired
the endpoint and closed the model host before reading the output twice.
The additional assertions in `15de11f6` check rejection of a malformed
marker and an envelope supplying a second output beside the certified pin.

A separate process served a 1 MiB synthetic encrypted string to the old
and new CPython 3.12 wheels. After warming a small real Compact call,
tracemalloc measured the calling process from invocation to return with
only usage inspected. The old wheel retained 1,052,389 Python bytes and
peaked at 2,101,895. The new wheel retained 3,442 and peaked at 9,928.
After explicit Python access to the output the new peak was 2,102,214.
These measurements cover Python allocations. Native allocations, total
process RSS and remote inference time were outside the measurement. The
native history splice still copies the output into its ordered replay JSON.

The model-enabled exception-disabled build passed all 41 CTests. The
checkout, installed 3.12 wheel and previous 3.12 image with current Python
each passed 108 focused tests with eight shape-specific skips. The final
negative assertions also passed against the installed wheel. The contract
type check covered 102 files, 21 boundary tests passed and the formal
inventory passed. History-cut, compact-run and model-registry TLC runs
verified 34 positive models and detected 93 expected mutants. On production
revision `ff560ab6` all eight local regression batches passed. Native
CPython 3.13 passed 9,388 with 99 skips and portable CPython 3.12 passed
8,616 with 871 skips.

Standalone Responses Count/Compact under Memcheck freed all allocations
and reported zero errors. Three Python-integrated compact, retirement and
cancellation cases passed with 240 bytes of definite loss in pydantic_core.
Three resident tool, restore and cancellation cases passed with 2,600
bytes of definite loss in pydantic_core and cryptography. Both integrated
processes reported zero indirect loss. The resident extension's ELF
`.text` grew by 9,600 bytes in this wheel. The IR and Responses image
`.text` sizes were unchanged. Hardware I-cache counters were not sampled.

The next body crossing is `CompactionCandidate.as_entry()` in the native
compaction engine. The two-segment installer and external archive hooks
currently consume its mutable L2 payload. The native turn table also
canonicalizes a Python seed on install. Frozen successor counting no
longer requires those operations.

## Native L1 compact installation and removal of the resident L2 cache

The native resident and slim roles omit the L2 store at composition,
including heat tracking and eviction. The portable Pal core retains that
store. Native memory packs expose an empty L2 collection. Explicit L2
writes report that the facility is unavailable. SQLite L3 recall still
returns hits and updates its existing usage policy. Portable memory alone
classifies those hits for hot or cool projection. A role with a workflow
generation records source references for its terminal result.

New resident checkpoints omit L2 entries, heat and top-of-mind fields.
Readers validate older projections and keep their L1 history, cut and
receipts. A role recovers cited references from old entries or from its
current `role_recall_refs` field. New role checkpoints carrying that field
require a reader that understands it. The resident checkpoint without
projection fields can be restored by the portable reader. Removal of L2
does not publish its old cached values into durable L3.

On native compact, the engine now delivers a window candidate to L1.
The built-in archive supplies a conversation reference and stages its
records before install. The generic turn table checks the frozen cut, then
calls the selected seed decoder and uses its ordinary replacement ticket.
The provider-specific window validator is supplied at the binding. An
ambiguous envelope was refused before publication and the same cut then
accepted the real seed. The loopback forbade Python history reads,
materialization of the output and construction of an L2 entry. It
compared the installed native replay and archive metadata by reading the
committed record. The portable recovery case resumed over the same window
and completed a subsequent semantic handoff.

An external decorator still receives its mutable entry. A separate probe
changed the opaque value from that hook and observed the authored value
in L1. A failure in the external archive stage left the original L1 intact.
The Dreaming/role regression now retrieves an actual document from the
pinned L3 generation and checks the role's terminal reference after restart.
Earlier runs of that regression still injected an entry through the retired
L2 write interface.

An isolated HTTP process served a 1 MiB opaque item to the previous and
current CPython 3.12 wheels. Starting from that native receipt, the probe
measured Python allocations for engine candidate construction and actual
history installation. It checked the stored string length with a cold
native table read after stopping tracemalloc.

| Python allocations during install | Previous wheel | Current wheel |
| --- | ---: | ---: |
| Peak bytes | 3,427,613 | 21,506 |
| Live bytes at return | 1,065,887 | 14,556 |
| Python view of opaque output created | yes | no |

These figures exclude model inference, native heaps and total process RSS.
The native seed owns a copy of the opaque output. The resident extension's
ELF `.text` grew by 18,816 bytes versus the previous wheel. The IR library
and Responses image had identical `.text` sizes to their previous builds.
No hardware I-cache counter was sampled.

The installed wheel passed 130 focused tests with eight shape-specific
skips. The previous image with the new Python implementation passed 101
focused tests with eight skips. All 41 CTests, the 102-file contract check,
21 architecture checks and the formal inventory passed. The history-cut,
compact-run and model-registry suites verified 34 positive models and
detected 93 expected mutants. This change uses the existing compact
transaction and history publication state machines.

Standalone native history Memcheck freed all allocations and reported zero
errors. The Python-integrated Compact-to-L1, real tool round and private
resident restore/shutdown cases all passed. Memcheck reported 240 bytes of
definite loss in pydantic_core, 1,920 bytes in cryptography and zero indirect
loss. It also reported 1,704 possibly lost bytes. No invalid read or write
was reported.

All eight local pytest batches passed on the final production revision
`1393687c`. Native CPython 3.13 passed 9,390 cases with 99 skips.
Portable CPython 3.12 passed 8,618 cases with 871 skips.

## Ordinary native requests after a compact install

The table publishes the standalone continuity message from its immutable
source record. It supplies the budget reader with the logical message and
the shape with the normalized message. Both carry the same model message
identity. A warm projection uses a read lease and requires the same
record token. The wire view can grow with subsequent settled turns.
History selection and cut membership use index data even with a seed.

The direct route covers an admitted settled selection with a single-message
seed, a stable instruction preamble, and a seed before the first visible
history message. An anchored text summary, a mixed seed record, duplicate
summary projection, leading history instructions, or an incompatible
artifact/model policy uses the existing compatibility placement. Older
table images can use their index facade and ordinary request codec.
External memory owners can still publish the existing public port. The
resident service advertises native seed projection as an optional capability.

The public turn compiler produced text and Responses window requests with
settled history and an active user turn. The test prohibited Python reads
of settled turns and verified the reused native L token. Restoring the
same checkpoint into an independent portable store produced equal message
values, estimated input and provider JSON. A private HTTP server received
both matching JSON requests. Another isolated server returned a 1 MiB
opaque compact item. The actual next Responses POST contained its exact
bytes once, matched the portable codec, and left the Python compatibility
output unread at submission.

The following CPython 3.12 wheel probe started just after installing that
1 MiB item. It measured ordinary turn assembly, budget measurement,
admission and L publication. The model estimated 151 tokens in both
builds. Measurements exclude inference and provider transmission.

| Python allocation peak in bytes | Previous wheel | Current wheel |
| --- | ---: | ---: |
| First ordinary request | 4,529,856 | 69,440 |
| Repeated ordinary request | 2,376,514 | 19,445 |

In three fresh processes per wheel, RSS growth across the first prepare
ranged from 8,744,960 to 8,769,536 bytes previously and 6,238,208 to
6,262,784 bytes now. These Linux samples include native allocations and
allocator retention. They describe this request fixture only. The resident
extension's ELF text section grew by 11,648 bytes. The IR library and
Responses image had identical text sizes. No hardware I-cache counter
was sampled.

The installed wheel passed 156 focused tests. The new Python code with the
previous wheel passed 122 with three current-binding tests skipped. That
mixed installation also completed the 1 MiB prepare with its compatibility
reader and the same estimate. All 41 CTests, 22 architecture and port checks, the
102-file contract type check, compact formatting and formal inventory
passed. The history-cut, compact-run and model-registry TLC suites checked
34 positive models and detected all 93 expected mutants. No state-machine
topology changed.

Standalone native history Memcheck freed all allocations. Integrated
post-compact tests reported 240 bytes definitely lost in pydantic_core
and 1,696 bytes possibly lost. Private resident HTTP/restore/shutdown
Memcheck reported 2,600 bytes definitely lost, with 240 in pydantic_core
and 2,360 in cryptography type initialization, and 1,264 possibly lost.
Neither integrated run reported an invalid read, invalid write or
indirect loss. The shutdown fixture used a short temporary directory to
fit the platform's Unix socket pathname limit.

All eight local pytest batches passed on production revision `1c3094e6`.
Native CPython 3.13 passed 9,394 cases with 99 skips. Portable CPython
3.12 passed 8,619 with 874 skips.

## Native request budget and asynchronous preflight

Production revisions `11226180` and `287c3160` share one native budget
measurement and policy decision on the model owner's FF lane. The static FF
blueprint binds limits and chooses local settlement, an optional count, or a
required count. Its synchronous runner borrows the constant blueprint. A
failed measurement reaches the receiver with its original code and diagnostic.
If counting is required, an owning receipt preserves the exact limits and
estimate of that request across concurrent measurements and host shutdown.
Provider settlement takes this receipt and the count outcome, with no second
IR submission. Optional count failure stays visible in advice. An opaque
native window without a baseline requires a count and preserves its failure.

The public asynchronous preflight resolves its endpoint once after refreshing
settings. A direct native count uses the model host's existing FF/libuv poll
descriptor. A repeat of the same request in the localhost test reuses the count.
The SDK counter keeps its worker path. The endpoint hooks, prepared request,
count-effect dispatch and public advice still cross the Python runtime. The
outer turn program retains its existing Jacquard transitions.

Fifteen differential cases compare the complete prepared request, count attempts
and failure outcomes against the portable implementation. An additional test
covers out-of-order settlement, use after model-host closure and conservative
estimates above the uint64 range. Local CTest passed 41 cases, the architecture
checks passed 22, mypy passed 102 files, and all 252 native sources passed the
compact format check. The existing HistoryCut, CompactRun and ModelRegistry
suites verified 34 positive cases and detected all 93 expected mutants.
The exception-disabled model host also passed through the installed CPython 3.12
wheel (141 focused tests, 8 skips). The current facade with the previous complete
native image passed 140, with 9 skips.

Standalone Memcheck for budget measurement, host destruction and late settlement
reported zero errors and all 6,003 allocations freed. Three integrated Memcheck
tests exercised public HTTP preflight, retained settlement and resident
HTTP/restore/shutdown. All passed. Memcheck reported 2,600 bytes definitely lost
(240 in pydantic_core and 2,360 in cryptography), zero indirectly lost and 1,264
possibly lost. It reported no invalid reads or writes.

All eight local pytest batches passed on `287c3160`. Native CPython 3.13
passed 9,410 with 99 skips. Portable CPython 3.12 passed 8,619 with 890 skips.

After CI finished, alternating the previous and current installed CPython 3.12
wheels on the same two logical CPUs measured warm local budget preparation for
a 64 KiB frozen prefix and a small new user message. Three fresh processes per
image took seven samples of 300 requests each. The medians of the process medians
were 151.09 µs previously and 100.77 µs now (33% less elapsed time). Both kept
the prefix unmaterialized and returned estimate 16,393 and target 94,872.
This measures the local preparation slice without provider I/O.

## Settling provider counts at their native completion

Production revision `82f2408b` carries the planned budget terms into the
model host's Count operation. Cache hits settle on the model lane at admission.
Streamed counts settle on that same lane as the existing Jacquard pull
transition joins. The stream owns either its assistant presentation data or
the immutable terms of this count. Both synchronous Next and FF/libuv poll
return the typed provider count, final target and premium-pricing flag in one
receipt. Existing native count consumers can still read the unpriced count
through the original port. Optional count failure retains its diagnostic and
uses the existing conservative settlement path. Python still dispatches the
decision to request Count and assembles the public advice.

A real HTTP regression forbids the separate settlement call on the successful
public preflight path, including cached reuse and generation. Another opens
two planned requests, consumes their replies in reverse order through poll
and synchronous Next, and checks each budget. Reusing a cached count with a
different price threshold reprices the original count without a network send.

User interruption follows the production Python turn contract. Before an
accepted contribution, the current generation can be discarded. An accepted
ordered tool batch settles and seals before stop prevents the next model
request. The fixture replays for both acceptance boundaries produced one
provider request, no outbox or delivery, and an interrupted closure on both
implementations. Before acceptance neither issued a tool. After acceptance
the call order, arguments and returned values matched for both tools. These
checks used the decoded native and reference v1 artifacts. The optional
strict sink comparison reported DIFFERENCE for both fixtures, including
causal links and evidence payloads. For stop-before-accept the demo edge also
reported uncertain submission when cancellation arrived during execution.
The bounded observation comparison does not establish full artifact parity.
The same two strict failures, including the uncertain cancellation record,
reproduced on the previous production revision `287c3160`.

The model-host and turn-program TLC suites verified 33 positive cases and
detected all 96 expected mutants. The exception-disabled build passed 41
CTest cases. The architecture checks passed 22, mypy checked 102 files, and
all 252 native sources passed the compact format check. The focused Python
suite passed 141 cases with 8 shape-specific skips in the checkout, the new
CPython 3.12 wheel, and with the new facade on the previous complete image.

Standalone Memcheck opened and consumed a real HTTP Count through the C++
port, closed the stream, repriced the cached result and shut down the host.
It observed one HTTP submission, zero errors and all 7,084 allocations freed.
Four integrated Memcheck tests passed. The process retained the previously
observed 2,600 bytes definitely lost (240 in pydantic_core and 2,360 in
cryptography), zero indirectly lost and 1,264 bytes possibly lost. There
were no invalid reads or writes.

All eight standard local pytest batches passed on `82f2408b`. Native CPython
3.13 passed 9,410 with 99 skips; portable CPython 3.12 passed 8,619 with 890
skips. The optional strict replay verdicts above are reported separately.

## Reusing the sealed tool surface across Count and Generate

Production revision `9c93202f` replaces the request's tool vector with an
immutable tool-surface pin. Inline definitions are validated once when
sealed. Execution's sorted native surface carries its uniqueness guarantee.
Unsorted inline tools retain their original order, and duplicate names can
still round-trip through the IR before a shape refuses them at admission.
Changing a request's history prefix or retaining a usage boundary copies the
pin. Budget matching uses pin identity or Python-compatible structural
equality when comparing different seals. Each shape still owns the mapping
from these definitions into the provider's request body.

The native IR test checks exact surface identity after decode, encoded parity
with inline definitions, rejection of simultaneous inline and pinned tools,
and invalid schemas. The HTTP test used execution's frozen-surface binding
and captured the request received from each of the four shape images. All
four matched the corresponding Python codec, including the tool order and
schemas. The ABI 16 host refused all four ABI 15 shapes, and the ABI 15 host
refused all four ABI 16 shapes with ABI_MISMATCH. The ELF model host records
`libpal_native_ir.so.16` as its runtime dependency.

An isolated release harness counted calls to C++ operator new and cumulative
requested bytes during one decode of an already parsed request with a
frozen tool pin. The three tool contracts taken from the offline replay
fixture fell from 49 allocations and 3,916 bytes to 11 allocations and
1,320 bytes. With 64 tools containing 8 KiB schema descriptions, the result
fell from 332 allocations and 542,576 bytes to the same 11 and 1,320.
These measurements exclude construction of the shared surface and provider
wire encoding. They measure transient allocation, not process RSS.

A direct model-host probe also presented the same duplicate tool definition
twice. All four shapes returned invalid_request/not_submitted. The complete
CPython 3.12 wheel passed 116 focused cases. The new Python source with the
previous complete native image passed the 10 frozen-surface and preview
cases. CTest passed 41 cases, the 22 architecture checks passed, mypy
checked 102 sources and all 252 native files passed compact format checking.
The model-registry TLC suite verified 29 positive cases and detected all
87 expected mutants. The tool surface adds no lifecycle transitions.

Standalone Memcheck on the native budget/IR driver reported zero errors
and all 34,048 allocations freed. All four HTTP shape cases passed under
integrated Memcheck. The Python process reported 240 bytes definitely
lost in pydantic_core, zero indirectly lost and 1,696 possibly lost. It
reported no invalid reads or writes.

After the eight local CI batches finished, three fresh processes per image
ran seven timed samples of 1,000 decoded requests each. Alternating old and
new builds on the same logical CPU within each workload, the median of the
process medians was 2.60 to 1.73 µs for the replay fixture and 23.70 to
1.76 µs for the 64-tool stress case. This times the isolated IR decode
with an already sealed tool surface, excluding model and HTTP latency.
Native CPython 3.13 passed 9,410 cases with 99 skips and portable CPython
3.12 passed 8,619 with 890 skips on revision `9c93202f`.

## Reusing the measured input for a provider Count

Revision `4dfe7136` keeps the decoded inline R and the pricing terms alive
in one native receipt when provider counting is requested. Python supplies
history handles at Count admission. The budget-only path releases its
request after measurement. The direct HTTP regression disables the Python
suffix encoder after measurement and compares the observed Responses Count
body with the portable codec. It covers cache hits, generation, scoped and
unscoped prefixes, active history plus an authored tail, and rejection of
a mismatched request or unknown message metadata before submission.

A separate installed-wheel probe reset the history owner before Count and
then consumed the detached prefix plus an inline tail. Responses, Anthropic
Messages and Gemini Interactions all sent the Python codec's Count payload,
with the compatibility history reader unopened. Current sources with the
previous CPython 3.12 native image passed all 25 selected compatibility
cases. The fresh CPython 3.12 wheel passed 56 cases with 8 shape-specific
skips. The focused development build passed 154 cases with the same 8 skips.
CTest passed all 41 cases, mypy checked 102 source files and the compact
format check covered 253 C++ files.

The public stop replays again matched on provider request count, tool order,
arguments, returned values, outbox, delivery and interrupted closure on both
sides of acceptance. The two optional strict sink verdicts still report
differences in recorded causal links and evidence payloads. The demo still
records unresolved submission when generation is abandoned before acceptance.
The model-registry and turn-program TLC suites passed 33 positive cases
and detected all 96 expected mutants. This change adds no lifecycle states.

Standalone Memcheck observed one real Count submission followed by a cached
Count, zero errors and all 6,731 allocations freed. The integrated preflight
test passed with 240 bytes definitely lost in pydantic_core, zero indirectly
lost and 1,616 possibly lost. The resident HTTP round, restore and shutdown
test passed with 2,600 bytes definitely lost (240 in pydantic_core and 2,360
in cryptography), zero indirectly lost and 1,264 possibly lost. Neither
process reported an invalid read or write.

All eight local CI batches passed. Native CPython 3.13 passed 9,410 tests
with 99 skips. Portable CPython 3.12 passed 8,619 tests with 890 skips.

After CI, the previous and current complete CPython 3.12 wheels alternated
on the same CPU. Each of three fresh processes per image warmed the public
preflight cache, verified exactly one HTTP submission, and timed five samples
of 20 cached preflights. With a 64 KiB authored suffix the median of process
medians fell from 1.092 ms to 0.946 ms. With 1 MiB it fell from 11.303 ms
to 10.053 ms. Instrumenting the Python envelope encoder separately showed
that the second encode (66,542 or 1,049,582 bytes) disappeared. The first
encode, for measurement, remained. Median tracemalloc peaks fell by 5,576
bytes in both workloads. These figures cover local cached preflight with
a Python-authored suffix and exclude provider latency, native heap and RSS.
Python still opens a requested Count and assembles the public advice.

## Reusing measured facts for an accepted usage boundary

On revision `ddc0020f`, a scoped generation keeps the measured request's
ordered fingerprint segments, tool surface, reasoning context and request
instructions until the response settles. A native response supplies its
existing terminal handle. The budget book adds only the response facts,
then publishes the usage total under the live cache-profile key. Later
measurements can replace the recipe while that generation is in flight.
Standalone preflight and compaction-only requests do not retain this receipt.

The two-turn HTTP regression disables the request encoder during usage
publication and compares subsequent estimates, baseline, growth and prefix
matches with the portable implementation. Direct host tests settle two
measurements in reverse order and change the cache profile between measure
and publish. They check mismatched request identity, wrong scope, oversized
boundary, equivalent tool schemas, replay changes, reasoning changes,
instructions and empty growth. The installed CPython 3.12 wheel passed 32
cases covering budgets, JSON/SSE generation and resident restore. The new
facade with the previous native image passed 26 selected cases with one skip
for its missing prefix capability.

The model-registry suite passed 30 positive checks and caught all 90 mutants.
The usage-prefix model explored 474 distinct states for two requests and two
profiles. Its three mutants check publication using the latest request, the
admission-time profile or a receipt belonging to a different request. The
production change transfers immutable data through the existing FF lane and
introduces no lifecycle transitions. CTest passed 41 cases, the architecture
suite passed 22, mypy checked 102 files and all 253 C++ files passed the
compact format check.

Standalone Memcheck planned a measured generation, sent one loopback HTTP
request, received a native terminal, closed its stream, published usage and
shut down the host. All 6,742 allocations were freed, with zero errors.
Integrated Memcheck passed the resident HTTP/restore case and the retained
boundary regression. It reported 2,600 bytes definitely lost in third-party
extension initialization (240 in pydantic_core and 2,360 in cryptography),
zero indirectly lost, 1,264 possibly lost and no invalid reads or writes.

All eight local CI batches passed on the production revision. Native
CPython 3.13 passed 9,411 tests with 99 skips. Portable CPython 3.12
passed 8,619 tests with 891 skips.

After CI, the previous and current complete CPython 3.12 wheels alternated
on one CPU. Three fresh processes per image timed five samples of 30
measurement/publication pairs. With a 64 KiB Python-authored suffix the
median publication time fell from 395 to 21 µs and the pair from 785 to
396 µs. With 1 MiB the publication fell from 6.450 ms to 0.044 ms and
the pair from 12.824 ms to 6.372 ms. All cases verified the successor's
baseline. Instrumenting publication separately showed one request encode
of 66,719 or 1,049,759 bytes on the old image and zero on the new image.
The Python allocation peak measured during the 1 MiB publication fell
from 2,366,227 to 2,489 bytes. These numbers describe local accounting
with a small authored assistant response. They do not measure whole-turn
latency or resident process memory.

## Sharing the measured request with Generate

Production revision `6ca3288a` lets a native generation attempt open the R
already decoded during its budget check. Provider Count can hold that same R.
The endpoint and effective request identity are checked before opening. Each
retry acquires its own stream and current mount. JSON and SSE both use this
contract. Preflight alone releases its input after any pending Count.

All four shape images sent the Python codec's expected body from a detached
compact input after its history owner was reset. Two openings from that input
used distinct stream IDs. A changed request or endpoint was rejected before
any HTTP submission. A Responses loopback checked Count and Generate against
the portable codec for active R, scoped L and unscoped preambles. The test
disables Python suffix encoding at both openings. The resident JSON/SSE tests
also check normal tools, interjections and second-turn history through HTTP.
The new CPython 3.12 wheel passed 38 selected cases. The current facade and
the preceding complete native image passed 12 compatibility cases.

The native and Python stop fixtures matched on both sides of tool acceptance,
including tool calls and results, delivery and interrupted closure. Neither
requested another LLM round. Both strict trace comparisons still report
differences in causal links and evidence payloads. The demo also records
uncertain submission when generation is abandoned before acceptance.

The model-registry and turn-program TLC suites passed 34 positive checks and
detected all 99 expected mutants. This slice reuses the existing lifecycle
transitions. The exception-disabled build passed 41 CTest cases. The compact
format check covered 253 native sources and mypy checked 102 Python files.

Standalone Valgrind Memcheck covered a real loopback generation from the
measured input, stream close, usage settlement and host shutdown. All 6,564
allocations were freed and Memcheck reported zero errors. Integrated Memcheck
completed resident HTTP, portable restore and detached generation. It found
2,480 bytes definitely lost in third-party initialization (2,240 in cryptography
and 240 in pydantic_core), zero indirectly lost and 1,264 possibly lost. It
reported no invalid reads or writes.

All eight local CI batches passed on the production commit. Native CPython
3.13 passed 9,411 tests with 99 skipped. Portable CPython 3.12 passed 8,619
with 891 skipped.

After CI the previous and current complete CPython 3.12 wheels alternated on
the same CPU. Three fresh processes per image each timed five samples of 20
measure/open pairs. Each stream was closed before the first pull and the
loopback listener observed no connections. For 64 KiB of authored R the
median Generate opening fell from 368 to 229 µs, and measurement plus
opening from 749 to 644 µs. For 1 MiB the opening fell from 4.535 to
2.980 ms, and the pair from 10.282 to 8.640 ms. The previous opening
encoded 1,049,754 bytes in Python in the 1 MiB case. The new opening
performed zero Python suffix encodes, and its traced Python allocation
peak fell from 2,366,940 to 3,990 bytes. Network transfer, token generation
and process RSS are outside this benchmark.

## Opening compact operations from the measured native request

Production revision `c4752897` adds `MODEL_AUX_INPUT_ENABLED`. Source Count,
DescribeCompact and Compact can reuse the R decoded by budget measurement.
The pending request and successor use independent receipts. The price-tier
probe also consumes its measured input. Shape admission and stream ownership
remain per operation, including close, cached Count and provider errors.

Local Responses HTTP tests compared the native requests, compact replay and
usage with the portable implementation for authored and frozen history.
They disabled the Python request encoder at auxiliary opening and checked
that a foreign endpoint or replacement request failed before submission.
The price probe returned over-limit at 41 against 30 and within-limit at 41
against 41, using one HTTP count. Polled tests covered pre-submission cancel,
repeated cancellation during Compact, release, cached counts and reuse.
This change adds no state transitions.

The exception-disabled development build and installed CPython 3.12 wheel
each passed 43 focused cases with eight skips. The current facade with the
previous complete native image passed six selected cases with two skips.
All eight local CI batches passed on the production commit. Native CPython
3.13 passed 9,411 tests with 99 skips and portable CPython 3.12 passed 8,619
with 891 skips. CTest passed 41 cases, the architecture checks passed 22,
mypy checked 102 files and the compact formatter checked 253 native files.
TLC checked 30 model-registry scenarios and found all 90 expected mutants.

Standalone Memcheck ran DescribeCompact, a loopback source Count, a Compact
and a cached Count from one measured input. It observed both expected HTTP
submissions with matching inputs, freed all 6,833 allocations and reported
zero errors. Integrated Memcheck passed three resident restore and compact
cases with 2,600 bytes definitely lost in third-party initialization (2,360
in cryptography and 240 in pydantic_core), zero indirectly lost and 1,264
possibly lost. It reported no invalid reads or writes.

A local benchmark compared the previous and current complete CPython 3.12
wheels on the same CPU. Three fresh processes per version each measured
five groups of twenty measure/DescribeCompact pairs. After the builds and
full CI, the median evidence query for a 64 KiB authored R fell from 231 to
90 µs and the pair from 645 to 517 µs. At 1 MiB the query fell from 2.998
to 0.323 ms and the pair from 9.686 to 6.427 ms. Python encoded 1,049,754
bytes during the previous 1 MiB query and zero during the new one. Traced
Python peak allocation during the query fell from 2,366,935 to 6,087 bytes.
These figures measure the local source description and exclude provider IO.

A separate compatibility build used clean Git archives of Flux Foundry
`2bc9627` and jacquard_atomic `6271410` with the same exception-disabled
Pal configuration. It passed all 41 CTest cases and 45 selected Python tests
covering real HTTP, cancellation, compact, restore and the live bridge
(eight skips). The concurrent Jacquard checkout passed all 68 tests including
30 TLC checks. The production CI and wheel above used Pal's existing pins.

## Compact preamble selection and native history installation

At `9fda5255`, the measured Responses description returns a detached
preamble and its effective effort. Frozen successor Count and history
installation borrow the chosen preamble alongside the opaque output. The
loopback regression forbids Python expansion of both values through install
and compares the stored window, usage, HTTP bodies and result with Python.
It also checks schema refusal for a populated prefix slot and rejection of
swapped handle kinds. Separate comparisons after host shutdown cover
Unicode decimal digits, final newlines, multiple dated messages and
substantive instruction edits.

On Linux, the four local CI batches passed in each mode. The CPython 3.13
native run recorded 9,412 passes and 99 skips. The portable CPython 3.12
run recorded 8,619 passes and 892 skips. All 41 native CTest cases passed,
as did 22 architecture tests and the 102-file mypy gate. A complete native
CPython 3.12 wheel passed 52 auxiliary and HTTP cases with 20 skips. The
new facade against the previous wheel passed 51 with 21 skips. The
history-only build imported successfully and handled a table query.
Production builds here used the configured FF and Jacquard revisions.

The model registry, history cut and compact run checks verified 35 safety
models with TLC and detected all 96 specified mutants. Standalone Memcheck
on selection, Count, Compact and shutdown freed all 6,960 allocations and
reported zero errors. Four integrated cases passed under Memcheck, including
the actual history installation and detached reads. There were no invalid
reads or writes. The process recorded 2,280 definitely lost bytes, with
2,040 in cryptography and 240 in pydantic_core initialization, zero
indirectly lost and 1,584 possibly lost.

A local CPython 3.12 benchmark described two already measured requests
and selected coverage after dropping a trailing developer date. Three
fresh processes per wheel each timed five groups of ten pairs on the same
CPU. Median elapsed time for a 64 KiB instruction was 1,085 µs on the
previous wheel and 175 µs on this revision. At 1 MiB it was 15.48 ms
and 1.27 ms respectively. The traced Python allocation peak at 1 MiB
was 4,200,864 bytes and 4,338 bytes respectively. This measures local
description and selection. It excludes provider IO, initial measurement,
history installation and explicit public reads. Authored successor
messages still pass through the Python request serializer, and the
outer compact count and submission sequence still runs in Python.

## Pinned compact replay in Python-authored request suffixes

At `a1f85f41`, ordinary authored messages can carry a compact replay into
native budget measurement, direct generation, Count and Compact. The facade
serializes a small replay envelope and binds each attached native value to
its inline message position and identity. The model lane validates those
positions before publishing the request. Old model images still receive
the portable envelope. The C++ model-host shared library has SONAME version
2 because its input values now own the slot records.

Loopback parity with Python covers the complete compact operation with a
frozen successor, an authored successor and a seed-only successor. The
test forbids public Python reads of the compact output and prefix during
native preparation. Cases added at `609d6a09` exercise the seed-only path
and verify four raw operations reject out-of-order slots before submission.
A separate installed-wheel check issues a valid raw Count after those
refusals and inspects its HTTP body. The budget test covers two pinned
messages separated by authored data, incorrect identities, duplicate
positions and invalid handle kinds.

The eight local Linux CI batches on the implementation revision recorded
9,412 passes and 99 skips on native CPython 3.13, and 8,619 passes and
892 skips on portable CPython 3.12. All 41 native CTest cases, 22
architecture checks and the 102-file mypy check passed. A fresh CPython
3.12 native wheel and the current facade against the previous wheel each
passed 52 auxiliary and HTTP cases with 20 skips. All three final parity
cases passed separately on both wheels and the local 3.13 build. The
history-only extension also built and imported. Model-registry and compact
TLC checks verified 33 safety models and found the 94 expected mutant
counterexamples.

Standalone Memcheck covered malformed admission, subsequent budget
measurement, Count and Compact with the pinned output present in both HTTP
bodies. All 7,523 allocations were freed with zero errors. Three integrated
cases passed under Memcheck with no invalid reads or writes. It reported
2,600 bytes definitely lost in third-party initialization (2,360 bytes in
cryptography and 240 in pydantic_core), zero indirectly lost, and 160
possibly lost.

A local CPython 3.12 benchmark obtained a real compact output over loopback
before timing repeated native budget measurements of an authored successor.
Three fresh processes per wheel each timed five groups of twenty warm calls
on the same CPU after CI. Median latency for a 64 KiB opaque item went
from 416 to 254 µs, and for a 1 MiB item from 5.74 to 4.28 ms. At 1 MiB
the inline envelope shrank from 1,049,841 to 1,209 bytes. Traced Python
allocation peak during the first measurement went from 7,356,884 to 17,343
bytes. The token estimates agreed at both sizes. The outer compact
preparation and count/submission sequence still runs in Python.

## Direct Responses compact admission

At `8d0940bf`, each direct compact call has a native Jacquard machine
for source, pending and successor budgets and the premium submission
receipt. Python drives the effects and assembles the replay. The loopback
parity cases forbid reading the Python pending-budget predicate on this
path. The compatibility path still works with the previous resident image.

The safety model explored 58 distinct states. Its three mutants produced
the expected counterexamples for early completion, unsolicited exact
counting and premature premium charges. The model registry and compact
checks together passed 35 safety models and detected 97 mutants. Native
CTest passed all 41 cases, the four architecture suites passed 22 cases,
and mypy checked 102 source files. The new admission source compiled
with exceptions disabled against both the project pin and the locally
merged Jacquard at `6271410`.

The new CPython 3.12 wheel passed 54 focused auxiliary and HTTP cases
with 20 skips. The current facade against the previous wheel passed 53
with 21 skips, including the test requiring the new entry point.
Standalone Memcheck covered exact-count receipts, refusal, compact
submission, successor acceptance and host shutdown over loopback. It
reported 7,523 allocations and frees and zero errors. Seven integrated
pytest cases passed under Memcheck. The integrated process reported
2,600 bytes definitely lost in cryptography and pydantic_core stacks,
zero indirectly lost and 1,264 bytes possibly lost.

All four CI batches passed locally on Linux in both configurations.
Native CPython 3.13 recorded 9,414 passes and 99 skips. Portable CPython
3.12 recorded 8,619 passes and 894 skips.

## Compact source tier on joined Count

At `df6fa17c`, the retained request holds the standard price threshold
from its measurement. Model host ABI 3 distinguishes a compact source
tier from a generation budget decision. Joined and cached compact-source
counts use the same native settlement and transmit only the tier to the
Python caller. Local tests cover two outstanding counts with independent
thresholds, changing the threshold on a warm exact-wire count, equality,
disabled pricing, missing input and preservation of an HTTP 400 with its
submission evidence. Both paths share the existing Count lifecycle model.

On Linux the focused native suite passed 82 cases with eight skips. All
41 CTest cases and 22 architecture checks passed. Mypy checked 102 source
files. TLC passed 35 model registry and compact safety checks and detected
97 expected mutant counterexamples. These models cover the existing
protocols. Edge-value and interleaving tests cover the C++ pricing guard.
Both the fresh CPython 3.12 wheel and the current facade with the previous
ABI 2 wheel passed 55 auxiliary and HTTP tests with 20 skips.

Standalone Memcheck covered invalid binding, streamed and cached price
settlement, subsequent raw Count, Compact and host shutdown. All 7,684
allocations were freed with zero errors. Six integrated cases passed
under Memcheck without invalid reads or writes. It reported 2,520 bytes
definitely lost (2,280 in cryptography stacks and 240 in pydantic_core
stacks), zero indirectly lost and 1,344 bytes possibly lost.

On a warm loopback price probe, 60 profiled calls reused one provider
count across the initial cold call and all warm calls. The warm calls
still invoked Python endpoint spec conversion 360 times.

All four local CI batches passed in each configuration. Native CPython
3.13 recorded 9,415 passes and 99 skips. Portable CPython 3.12 recorded
8,619 passes and 895 skips.

## Native effective request policy and immutable endpoint facts

At `dbe21520`, the native compiler resolves the declared thinking mask,
explicit or frozen selection, lowest supported level, model output
ceiling, reasoning context and manual thinking budget. The existing
settings service supplies a configured value only when required. The
stateless C++ decision has explicit refusal codes and builds with
exceptions disabled. The existing portable compiler remains a parity
oracle. Validated endpoint specs retain deeply frozen JSON capabilities
and cache their fingerprint. Replacements and raw configuration still
require validation.

The local parity matrix compared 2,560 policy combinations, including
invalid level and budget values, settings persistence and very large
integers. Real compact loopback tests observed the native compiler for
source, pending and successor preparation through the runtime facade.
Both complete local CI configurations passed: 9,417 passes and 99 skips
in native CPython 3.13, and 8,620 passes and 896 skips in portable
CPython 3.12. All 41 CTest cases, 22 architecture checks and the 102-file
mypy check passed. The unchanged model-registry and compact verifiers
passed 35 TLC safety checks with all 97 expected mutant counterexamples.
The fresh 3.12 wheel passed 56 auxiliary and HTTP cases with 20 skips.
The new facade with the preceding image passed 55 with 21 skips.

Standalone Memcheck ran the policy refusal and admission paths followed
by real loopback Count, tier settlement and Compact. It recorded
7,684 allocations and frees and zero errors. Eight integrated cases
passed under Memcheck without invalid reads or writes. The integrated
process reported 2,600 bytes definitely lost (2,360 in cryptography
stacks and 240 in pydantic_core), zero indirectly lost and 1,264 bytes
possibly lost.

The warm source tier profile showed full endpoint validation calls
fall from 360 to 60 over 60 queries. After CI, an unprofiled comparison
of the complete previous and new CPython 3.12 wheels used the same CPU
affinity, three fresh processes per version, and seven groups of 200
warm loopback cache hits per process. The median of process medians
fell from 381.59 to 323.05 microseconds (15.3 percent less elapsed time).
The initial Count was the only HTTP request in each process. The
comparison measures local query preparation and cached Count settlement,
including the Python facade. It does not measure provider latency or the
whole resident.

## Retained effective policy through native request assembly

At `04c8da5e`, the compiled policy result carries its effective settings
as an opaque value. The owning Portal input takes a typed copy into the
FF model lane. Budget and direct request decoding use this value and
validate the authored temperature and tool choice. A full inline policy
with a retained value, missing authored fields, a missing or mismatched
handle, and invalid authored temperature are refused. A replacement of
the public policy drops the handle. Public serialization and previous
images still receive the complete original policy.

The 2,560-case policy parity matrix passed with the retained compiler,
including loss of the pin on an authored replacement. The direct
compact tests observed native policy pins on source, pending and
successor inputs. A representative policy's inline JSON fell from
188 to 40 bytes while the public JSON remained complete. The real
resident HTTP acceptance was updated to read the new envelope shape and
verify both the tool and policy pins. The original internal assertion
assumed a string and failed; the corrected real resident suite passed
all 39 cases. The fresh CPython 3.12 wheel passed 57 auxiliary and HTTP
cases with 20 skips, and the current facade against the preceding wheel
passed 56 with 21 skips.

All 41 CTest cases, 22 architecture cases and the 102-file mypy check
passed. The model registry and compact verifiers passed 35 safety
models and observed 97 expected mutants. Standalone Memcheck ran the
retained policy decoder, a conflicting inline refusal, budget parity,
Count and Compact. It freed all 9,416 allocations with zero errors.
Five integrated cases passed after the assertion update. The integrated
Memcheck reported no invalid reads or writes, 2,600 bytes definitely
lost (2,360 in cryptography stacks and 240 in pydantic_core), zero
indirectly lost and 1,264 bytes possibly lost.

One initial concurrent CI run of the unchanged HTTP bridge echo
driver exited with SIGABRT and no diagnostic. Thirty repeated original
driver echoes and thirty repeats with a temporary source-location
diagnostic completed. The failure was not reproduced, and its cause
remains unconfirmed.

After rerunning the two affected native CI batches and their corrected
portable assertion, the local complete suite recorded 9,418 native
passes with 99 skips and 8,620 portable passes with 897 skips. The
two previously failed batches both completed with no failures.

The post-CI CPython 3.12 wheel benchmark repeated the previous protocol
on a single CPU with three fresh processes per version and seven groups
of 200 warm exact-wire Count cache hits. Median local query latency was
329.79 µs before and 329.18 µs after. This difference is within the
run-to-run variation. The model-host ELF .text section changed from
604,456 to 607,720 bytes and the IR library from 246,901 to 248,245
bytes. Instruction-cache hardware counters were unavailable because
perf is not installed on this machine. The retained-value slice improves
ownership and removes the effective policy JSON round-trip; the measured
end-to-end local time was essentially unchanged.

## Compact Count ownership on the FF model lane

At `ecc22635`, each compact run retains its admission machine on the
model lane. A measured generation input supplies the original exact
source seal, physical window, provider maximum, standard tier, estimate
and target. Count preparation reserves one receipt per attempt and
stage. The cached and streamed paths settle on the same owner. Pending
input that fits locally bypasses both the wire projection and the poll
channel. The Jacquard phase reaches Binding after successor budget
verification, then accepts the caller's current adapter identity
receipt. Success, failure and cancellation explicitly retire the run.
A late receipt keeps its Count submission extent and cannot mutate a
new run.

Tests exercised independent outstanding attempts, a wrong source seal,
out-of-order and duplicate openings, cached settlement, local and exact
pending checks, successor refusal, capacity recovery, stale receipts and
real cancellation in Count and Compact. The real compact parity fixture
forbids both the former scalar Count program and the facade-owned
admission machine on the new path. The focused suite passed 86 cases
with eight skips. The new generated Binding transition and its safety
model passed TLC. The new Count ownership model explored 92,113 distinct
states, including replay after replacement. Negative models expose early
Binding, mismatched owners and mismatched targets. The full native model
registry and compact checks passed 36 safety models and detected 100
expected mutants.

All 41 CTest cases, 22 architecture checks and 102-file mypy checks
passed. The freshly packaged native CPython 3.12 image passed 59 HTTP
and auxiliary cases with 20 skips. The facade with the preceding ABI 4
image passed 57 with 22 skips, including the two owner-specific
cancellation cases. Standalone Memcheck exercised native compiled
policy, measured Count, Compact, successor verification and final
attempt removal. All 10,135 allocations were freed with zero errors.
Eleven integrated cases passed under Memcheck, reporting no invalid
reads or writes. The integrated process reported 2,600 bytes definitely
lost (2,360 in cryptography initialization and 240 in pydantic_core),
zero indirectly lost and 1,264 bytes possibly lost.

Both complete local CI suites passed. Native CPython 3.13 recorded
9,420 passes with 99 skips. Portable CPython 3.12 recorded 8,620
passes with 899 skips.

A post-CI comparison of the full preceding and new CPython 3.12 wheels
used the same CPU, three processes per version, and five groups of 60
real loopback Compact calls per process with a pending successor. The
two exact Count requests were warmed before measuring. Each measured
Compact still made an HTTP request. Median group latency across
processes was 1,962.63 µs before and 2,052.95 µs after (4.6 percent
higher). Median per-process p95 moved from 2,019.70 to 2,085.73 µs
(3.3 percent higher). The model host .text section grew from 607,720
to 647,976 bytes. The caller still separately opens and retires the
attempt and reports describe/submission receipts. These remaining
lane crossings are candidates for coalescing in the next native
compact orchestration work. No local latency improvement is claimed
from this ownership migration.

## Compact description and submission settlement on the owner lane

At `dbd025c9`, the resident attempt receives source and optional pending
description receipts in order. It binds the exact measured source and
pending seals. The final description authorizes one submission. The
submission opening obtains the target within the lane and attaches its
attempt identity to the host stream. The joined provider proposal
advances the Jacquard admission machine to successor verification.
The final adapter receipt completes and retires the run in one command
after replay packaging. New ABI 6 images refuse the old scalar
description/submission control actions. Previous images keep their
existing path.

The loopback parity tests forbid the previous scalar gates, require only
the complete-binding control on success, and forbid a second finish call.
Direct tests cover a pending description before source, duplicate and
wrong source receipts, unapproved or repeated submission, a premature
submitted control, and a late proposal after attempt retirement with
its original submission extent. The 86-case focused native suite
passed with eight skips. Real cancellation during Count and submitted
Compact remains covered.

The updated Count/submit ownership model explored 1,229,873 distinct
states. The new evidence model verifies ordered description before
authorization. The model registry and compact suites passed 37 safety
models and detected the 104 expected mutants, including unjoined
submission, unretired success, skipped evidence and pending before
source. All 41 native CTest cases, 22 architecture cases and the
102-file mypy check passed. Standalone Memcheck exercised actual
owned Describe, Compact and successor Count and final retirement:
all 10,261 allocations were freed with zero errors.

The fresh ABI 6 CPython 3.12 wheel and current facade with ABI 5 each
passed 59 auxiliary and HTTP cases with 20 skips. Eleven integrated
Memcheck cases passed with no invalid reads or writes. It reported
2,600 bytes definitely lost in cryptography and pydantic_core
initialization stacks, zero indirectly lost and 1,264 bytes possibly
lost. Both full local CI configurations passed after one native batch
retry: 9,420 native passes with 99 skips and 8,620 portable passes with
899 skips. The first native batch run reported libcurl code 56 at
upload reuse in the unchanged standalone HTTP driver. Thirty direct
repetitions and the whole rerun batch passed. The original receive
failure has no confirmed root cause.

The post-CI loopback benchmark measured the same complete wheels
in alternating order on one CPU, with three fresh processes, two
warmed exact Counts and five groups of 60 actual Compact calls per
process. ABI 4 before moving Count ownership measured 1,954.74 µs
median and 2,004.73 µs p95. ABI 5 measured 2,032.52 and 2,067.65 µs.
ABI 6 measured 2,034.36 and 2,065.90 µs. Median local latency and p95
are essentially unchanged from ABI 5. The model-host .text section
grew from 647,976 to 685,480 bytes. The ownership consolidation
removed three separate lane commands on success, yet this workload
has not recovered the earlier Count-owner regression. The attempt
creation and repeated bound-request preparation remain migration work.

## Compact attempt admission during source preparation

At `b09d76af`, one typed model-lane request measures the source, runs the
existing constexpr FF budget policy, retains its exact GenerateSeed and
registers the compact attempt before returning. The attempt uses the same
Jacquard admission and count ownership relation; neither its topology nor
the shape image ABI changed. The additive model-host capability
`MODEL_COMPACT_PREPARE_ENABLED` selects the combined operation. Earlier
resident images retain their existing separate admission path. Capacity
refusal is explicit and a failed measurement does not create an attempt.
The facade transfers the returned attempt identity to the existing cleanup
scope before decoding the remaining budget receipt, including failure
after that identity becomes available.

The direct parity fixture forbids the old separate begin operation.
Additional tests verify uncounted preparation, capacity refusal without a
published identity, admission with the exact retained input and rollback
after injected receipt failure before HTTP submission. Count and Compact
cancellation still join and retire the same attempt. The focused suites
passed 125 cases with eight skips, plus the added receipt-failure case.
All 41 native CTest cases, 22 architecture tests, 102-file mypy and compact
format checks passed. The regenerated relation checks and actual TLC
registry/compact runs passed 37 safety models and detected 104 expected
mutants. Both full local CI suites passed without retry: 9,421 native
passes with 99 skips and 8,620 portable passes with 900 skips. The new
CPython 3.12 wheel passed 60 auxiliary and HTTP cases with 20 skips.
The same facade with the preceding ABI 6 image passed 59 with 21 skips.

Standalone Memcheck exercised the combined source admission through
owned Describe, Compact, successor Count and retirement. All 10,258
allocations were freed, with zero errors. Twelve integrated Memcheck
cases passed, with no invalid reads or writes. The integrated process
again reported the independently observed third-party import losses
(2,600 bytes definitely lost, zero indirectly lost and 1,264 possibly
lost); these are not suppressed or claimed as whole-process leak freedom.

After CI, the previous and new complete CPython 3.12 wheels ran on the
same CPU in alternating order with three processes per version. Each
process warmed the two Count requests and measured five groups of 60
real loopback Compact calls. Median group latency was 2,011.47 µs before
and 2,022.05 µs after; median per-process p95 was 2,053.23 and 2,058.91 µs.
The new model-host .text section grew from 685,480 to 702,184 bytes. One
owner-lane operation has been removed, but no latency improvement is
claimed. The repeated request-policy/projection preparation and replay
packaging after joined Compact remain the next native ownership targets;
reducing duplicated compiled paths and measuring instruction footprint
remain performance work.

## Sealed native compact replay marker

At `75fe9501`, the compact marker's route, adapter, covered prefix and
effort fields are constructed in native code. The prefix is selected from
the existing native description evidence and pinned without serializing
or cloning it through Python. A second immutable marker binds the verified
successor count and shares the selected prefix. The Python replay envelope
holds the native output and marker handles; its legacy mapping reads are
lazy. Inline R and frozen history insertion/install carry those handles
with an empty marker slot, not a serialization of the marker fields.
The native attachment refuses replaced or nonempty slots and a different
endpoint/model binding. The old scalar/prefix receipt path remains for older
images. The model-host SONAME is now 7 because its compact slot layout has
changed; the shape ABI and generated state relations are unchanged.

The real direct-vs-portable compaction fixture forbids the earlier prefix
selection call and marker field reads during native compaction and history
installation. It checks the final count, unchanged unbound marker, duplicate
binding refusal, malformed slots, reversed pin types and route rejection,
including native frozen successor insertion. The final replay, compact
wire sequence, diagnostics and installed durable history match the portable
path. The focused tests passed 126 cases with eight skips. All 41 CTest
cases, 22 architecture tests, the 102-file mypy check, and compact formatting
passed. The actual TLC registry and compact runs passed 37 safety models
and detected 104 expected mutants. Both complete local CI suites passed
without retry: 9,421 native passes with 99 skips, and 8,620 portable passes
with 900 skips. The fresh CPython 3.12 wheel and current facade with the
preceding ABI 6 image each passed 60 auxiliary and HTTP cases with 20
skips. The history-only image also built and imported with history enabled
and model/marker capabilities disabled.

Standalone Memcheck exercised a sealed marker in source preparation,
a wrong-route refusal, owned Describe, Compact, successor Count and
retirement. All 10,628 allocations were freed with zero errors. Twelve
integrated Memcheck tests passed without invalid reads/writes. Definite
loss was 2,480 bytes (2,240 in cryptography initialization and 240 in
pydantic_core), zero indirect bytes, and 1,384 possible bytes. The known
third-party initialization stacks are not suppressed; the whole Python
process is not claimed leak-free.

The post-CI alternating loopback benchmark on one CPU used the preceding
and new complete CPython 3.12 wheels. For each of three processes per
version, two exact Counts were warmed and five groups of 60 actual Compact
requests were measured. Median group latency was 2,020.40 µs before and
2,023.32 µs after. Median process p95 was 2,055.04 and 2,055.18 µs. The
change is effectively flat on this workload. The model-host .text grew from
702,184 to 705,128 bytes, and the resident extension .text from 3,336,696
to 3,360,504 bytes. No latency or instruction-footprint reduction is claimed.
Joining the evidence and marker directly with its attempt and avoiding
repeated successor request preparation remain native ownership work.

## Compact replay evidence, proposal and count joined on the attempt

At `1ad54342`, admitted replay attempts retain the source/pending
description and choose the covered prefix on the model lane. The shape
provider evidence no longer crosses the direct facade as a prefix
receipt: only its admission decision does. The host captures the
interpreter's exact Unicode decimal ranges at bootstrap, not on the FF
lane. The joined Compact proposal transfers its output into one immutable
native pin held with the marker by the attempt. A separate owned proposal
observation carries those pins and reporting metadata. Its size is 64
bytes on the tested machine; the ordinary host observation remains 120
bytes and the old and new observed variants are both 128 bytes with
equal alignment. The new marker capsule is admitted by the existing
exact-kind detached IR certificate, not a change to the fd capability
allow-list.

The owner checks the actual projected successor continuity seed against
its joined output and marker before opening Count. It only records a
count after the existing Jacquard successor check succeeds. Owned
completion consumes that retained count and adapter-binding result,
returns the bound marker and retires the attempt in one command. The
caller has no count parameter and cannot reuse the old scalar completion
path for an owned attempt. Incompatible prepared source/model, premature
or repeated completion, out-of-order evidence, a missing/replaced
successor proposal or marker, and a changed adapter are explicitly
refused. The existing submitted/premium failure disposition remains.
The host ABI is 8; the shape service ABI is unchanged.

Direct parity tests forbid the standalone marker seal/bind and the old
scalar completion; Unicode decimal dates, frozen/projected successor
history, final replay and exact observed provider payloads match the
portable path. Direct owner tests exercise the refusal paths above and
assert no HTTP count for an unrelated successor. The focused suite
passed 126 cases with eight skips. The updated CompactEvidenceSafety
model explored 43 distinct states; the four new expected counterexamples
cover missing marker retention, missing proposal join, wrong successor
replay and wrong published count. The full TLC registry and compact runs
passed 37 safe models and detected 108 expected mutants. All 41 CTest
cases, 22 architecture tests, the 102-file mypy check and compact
formatting passed. Both local full CI configurations passed: 9,421 native
passes with 99 skips and 8,620 portable passes with 900 skips. The new
CPython 3.12 wheel and current facade with the preceding ABI 7 image
each passed 60 auxiliary and HTTP tests with 20 skips.

Standalone Memcheck exercised owned source admission, Describe, joined
Compact output and marker, exact successor Count and owned completion.
All 10,826 allocations were freed with zero errors. Twelve integrated
Memcheck tests passed without invalid reads/writes. Definite loss
remains 2,600 bytes in previously isolated cryptography and pydantic_core
initialization stacks, zero indirectly lost and 1,264 possibly lost.
These losses remain unsuppressed.

Post-CI loopback timings used the previous and new complete CPython 3.12
wheels on the same CPU, alternating three processes per version, each
with two warmed exact Counts and five groups of 60 real HTTP Compact
requests. Median group latency was 2,035.39 µs before and 2,030.32 µs
after. Median per-process p95 was 2,071.22 and 2,075.49 µs. This is
effectively flat; no p95 improvement is claimed. Model-host .text moved
from 705,128 to 731,688 bytes, and the resident extension .text from
3,360,504 to 3,371,576 bytes. Hardware I-cache counters are unavailable:
perf is not installed and perf_event_paranoid is 3. The repeated
successor request preparation and remaining repeated configuration
binding are still native ownership/performance targets.

## Successor construction and budget settlement on the native model lane

At `bce7f594`, Describe retains the actual bound source/pending projection
on its attempt. The successor operation constructs the continuity seed
from that attempt's joined output and marker and splices it immediately
after the logical preamble of the pending projection. Without pending
input, the retained source's effective policy, instructions and tool
pins form the new one-message request. Existing frozen message slices are
reused. The additive IR splice preserves the metadata view; the old raw
history insertion contract is unchanged. A new native budget entry consumes
the exact constructed RequestRef, not an encoded envelope. The existing
replay guard, usage boundary and constexpr FF pricing program compute the
new target before the move-only successor candidate reserves Count.
The Python facade supplies only the current route, guard and budget
configuration; it does not construct a successor IR or recompile its
generation policy. The additive host/IR symbols retain host ABI 8 and
shape ABI. No native refusal invokes the compatibility compiler.

The eligibility check preserves external policy changes and authored
hooks; `5852b9d1` additionally requires an exact built-in hook contract
rather than assuming every subclass with empty callback fields is
effectless. The real six-case portable/native differential verifies
ordinary and frozen pending projections, a source-only replay, authored
instructions, a changed configured thinking policy during Compact, and
an overridden hook implementation that depends on the message count.
The reusable cases forbid a second successor compile, verify one
native successor opening and require the same provider Count payload and
final durable replay. Direct owner tests verify malformed replay policy,
invalid verification mode, wrong mount model, duplicate opening and
both ordinary and premium successor budget disposition; the new target
is not borrowed from pending admission.

On the final hook-contract commit, both complete local CI configurations
passed without retry: 9,424 native passes with 99 skips and 8,620 portable
passes with 903 skips. The six targeted parity cases and 22 architecture
tests passed, as did the 102-file mypy check. The C++ and TLA sources are
identical to the preceding verified commit: all 41 CTest cases, compact
formatting, formal inventory and actual TLC registry/compact runs passed.
The updated CompactEvidenceSafety explored 69 distinct states and the
checker detected the two additional missing-base and unmeasured-successor
mutants. Across the model suites there are 37 safe models and 110
expected mutant counterexamples. The fresh CPython 3.12 wheel and final
facade against the preceding ABI 8 wheel each passed 63 HTTP and
auxiliary cases with 20 skips.

Standalone Memcheck exercised the actual native-owned successor opening,
typed budget refusal, exact Count and completion. All 12,651 allocations
were freed with zero errors. Fifteen integrated Memcheck cases passed
without invalid reads/writes; the unsuppressed whole-process losses are
the previously reproduced cryptography/pydantic_core initialization
stacks (2,600 definite bytes, zero indirect bytes, 1,264 possible bytes).

Post-CI measurements alternated the preceding and final CPython 3.12
wheels on one CPU using three processes per version. For Compact each
process warmed two exact Counts and measured five groups of 60 actual
loopback HTTP Compact requests. Median group latency decreased from
2,017.16 to 1,850.57 µs; median per-process p95 decreased from 2,066.52 to
1,882.07 µs (8.9 percent). A separate Generate admission check measured
budget preparation and a real native Generate opening, closed before
provider submission, in five groups of 30 requests per process. For a
64 KiB inline input, median group latency was 647.93 versus 637.57 µs
and p95 was 669.60 versus 646.75 µs. For 1 MiB it was 9,259.87 versus
8,776.93 µs and p95 9,424.87 versus 9,023.11 µs. These workloads show
no observed Generate admission regression; they do not establish a
whole-resident speedup or a live-provider latency improvement.
Model-host .text grew from 731,688 to 770,472 bytes and resident extension
.text from 3,371,576 to 3,379,512 bytes. As before, hardware I-cache
counters were unavailable. Repeated endpoint configuration binding and
the remaining hot model/turn effect boundaries are still migration work.

## Retain exact endpoint configuration across admissions

At `f68b8cb8`, the Portal host calls accept either the previous raw mount
tuple or an immutable native configuration pin. Generate, retained Count,
Describe, Compact and native successor opening all use the same typed
mount request. The endpoint compiler resolves credentials at each
admission, but creates a configuration only when its bound lineage,
credential or exact replay-binding tuple changes. Cache hits avoid shape
path resolution, options assembly/JSON, header tuple conversion and
the repeated native copy of those values. The cache is bounded and
cleared/pruned on refresh, retirement, retain and shutdown. It admits
only exact built-in immutable string tuples as cache keys; it does not
trust equality of arbitrary metadata objects. `52df5cec` seals the native
pin by constructing the immutable allocation from an owning value, so
the identity fast path cannot be defeated by a mutable shared alias.
The FF owner still validates and publishes changed configuration before
selecting its generation. Equal independent pins and legacy raw values
retain exact equality semantics. A pin cannot authorize publication or
submission. Old prepared streams continue to own their generation.
The host SONAME is 9; the shape service ABI does not change.

The real local HTTP tests verified unchanged credential re-resolution
with one encoded configuration, credential rotation and explicit refresh,
wrong endpoint refusal, invalid mount without replacement, concurrent
different configurations and correct retained stream credentials.
The updated ModelHostAdmissionSafety model explored 132 distinct states,
including separate pins for equal configuration and a retired current
generation. The new mutant that reuses any active configuration was
rejected. In total the actual TLC checks passed 37 safe models and
detected 111 expected mutants. The state topology is unchanged.
The full local CI batches passed 9,425 native cases (99 skipped) and
8,620 portable cases (904 skipped). These batches began at
`f68b8cb8` during the final encapsulation-only rebuild; the final
`52df5cec` build independently passed 95 focused cases (8 skipped),
all 41 CTest cases, and 82 installed CPython 3.12 wheel cases (21
skipped). The preceding ABI 8 image with the new Python facade passed
81 cases (22 skipped). The 22 architecture checks, 102-file mypy
check, compact formatter and formal inventory passed.

Standalone Memcheck on the sealed pin exercised retained Count, Describe,
Compact, invalid opening, successor Count and completion. All 12,624
allocations were freed with zero errors. Seventeen integrated tests on the
first implementation and two targeted tests on the sealed implementation
passed without invalid reads or writes. The unsuppressed integrated
definite losses were 2,600 and 240 bytes respectively, in previously
isolated cryptography/pydantic_core initialization stacks; indirect loss
was zero. Possible losses were 1,264 and 1,696 bytes respectively.

Post-CI comparison against the preceding complete CPython 3.12 wheel
used one pinned CPU, alternating three processes per version. Each
process warmed its workload and measured five groups: 60 real loopback
Compact calls or 30 budget-and-Generate admissions closed before
provider submission. Generate uses the retained pin in the new image
and the raw config in the previous image. The table reports median group
latency and median per-process p95, in microseconds:

| Workload | Previous median / p95 | Native config pin median / p95 |
| --- | ---: | ---: |
| Generate, 128 B | 139.51 / 147.35 | 95.18 / 100.22 |
| Generate, 64 KiB | 636.45 / 646.71 | 578.10 / 591.82 |
| Generate, 1 MiB | 8807.24 / 9024.47 | 8678.47 / 8790.84 |
| Loopback Compact | 1872.25 / 2654.74 | 1489.00 / 1536.62 |

The original run showed process-to-process timing variation; a second
four-process-per-version comparison reversing the ordering every other
pair again favored the pin (median per-process p95: 202.97 vs 101.81,
902.25 vs 581.40, 12438.71 vs 8784.22, and 2286.42 vs 1544.49,
respectively). The smaller admissions show the clearest reduction in
fixed overhead. These are local measured workloads, not live-provider
latency or a fixed whole-resident speedup. Model-host .text rose from
770,472 to 773,288 bytes, resident extension .text from 3,379,512 to
3,381,752 bytes. Hardware I-cache counters remain unavailable (perf
not installed; perf_event_paranoid is 3).

## Keep committed assistant previews on the native owner

At `7d735d03`, a joined host observation carries the exact commit count
and, for a tool commitment, the owning immutable delta of the matching
tool call. The existing FF owner remains the only call/item index and
duplicate-validation authority on this path. The Python compatibility
adapter no longer retains a second call/item index or reconstructs the
whole committed-item metadata list for every text, reasoning or tool
preview. The detached immutable preview prefix supplies an ordered
commit list only on an explicit compatibility read; zero commitments
need no read. Metadata is paired with the exact preview receipt;
authored conversion to ordinary parts materializes immutable metadata.
The prior observation format remains accepted on older resident images.
The shape ABI and preview tree layout are unchanged; the host SONAME
is 10 and the IR library adds a read-only symbol without a layout change.

A real SSE Anthropic response with text, a tool call and later text
was compared observation-by-observation with the portable Python codec.
The two streams agree on the ordered committed prefix, linked tool
call, visible parts and finish reason, modulo their independently
allocated message IDs. No compatibility commit read occurred during
native generation. After joining the host, each retained prefix remains
readable and independent of later observations; repeat reads reuse
the immutable compatibility value. The standalone driver also reads
both an early and a later preview. The ModelPreviewCommitSafety payload
model extends the generated host stream relation, explored 121 distinct
states, and detected missing tool linkage, duplicate commit and live
instead of captured-prefix reads. Across actual TLC registry/compact
runs, 38 safe models passed and 114 expected mutants were detected.
No new handwritten lifecycle transition was introduced.

The exception-disabled native build, 176 focused tests (8 skips),
41 CTest cases, 22 architecture checks, 102-file mypy check, formatter
and formal inventory passed. Both complete local CI configurations
passed: 9,426 native passes (99 skipped), 8,620 portable passes
(905 skipped). The new CPython 3.12 wheel passed 83 HTTP and auxiliary
cases (21 skipped); the current facade against the previous host ABI 9
wheel passed 82 cases (22 skipped).

Standalone Memcheck exercised the long preview tree, commit prefix reads,
exact L1 publication and detached history lifecycle. All 334,096
allocations were freed with zero errors. Seven integrated Memcheck
cases covered the private resident generation, tool round, tool context
publication, exact commitment parity and joined cancellation. No
invalid memory access was observed. The unsuppressed process-wide losses
were the previously isolated cryptography/pydantic_core initialization
stacks (2,600 definitely lost bytes, zero indirectly lost, 1,264
possibly lost).

After CI, the prior and new complete CPython 3.12 packages were compared
using the same four physical CPU cores, four processes per version,
reversing the ordering every other pair. Each process warmed five
requests and measured five groups of real local HTTP/SSE generations.
The consumer counted semantic observations without materializing the
preview metadata. Each block contained four text fragments and a
commit (5 observations). Reported units are microseconds; p95 is the
median of the four process p95 measurements.

| SSE blocks | Previous median / p95 | Native prefix median / p95 |
| --- | ---: | ---: |
| 1 | 1073.08 / 1325.02 | 1080.49 / 1410.09 |
| 16 | 4422.34 / 4954.27 | 3582.48 / 4153.85 |
| 64 | 23623.91 / 24232.19 | 11226.68 / 12353.71 |

For 16 and 64 blocks p95 fell 16.2 and 49.0 percent respectively.
The single-block p95 increased in this run; another balanced single-block
comparison yielded 1245.33 vs 1454.19 µs with overlapping per-process
ranges. A one-block/128-text-fragment workload gave median 4599.51
vs 4556.04 µs and p95 4986.54 vs 5115.39 µs. No short-stream latency
improvement is claimed. The preliminary single-CPU streaming comparison
was stopped because it serialized the competing FF, transport and
consumer threads (both versions exceeded 600 ms for 64 blocks); it is not
used for the comparison. Model-host .text grew from 773,288 to 775,272
bytes, IR .text from 248,245 to 251,765, resident .text from 3,381,752
to 3,385,656. Hardware I-cache counters remain unavailable.
The remaining resident-only presentation path still constructs public
Python preview updates before consuming just the text/reasoning delta;
that is a separate boundary-reduction target.

## Native resident presentation projection of joined poll receipts

At `2f5c6af3`, the resident's deferred stream accepts a dedicated typed
presentation receipt rather than public assistant preview updates.
The Portal operation `take_presentation_poll` calls the existing
`take_observed_poll` FF owner command. Its converter projects the already
joined observation to a fragment, semantic kind and detached preview
facts. Tool and item observations do not serialize tool arguments or
item metadata, and no assistant delta capsule is sent to the resident.
Nonsemantic activity, typed failure, cancellation and the authoritative
terminal retain their prior receipt forms. The immutable preview pin
remains available for exact partial-response failure/timeout evidence.
Public generation retains the full IR update and native delta contract.
The private stream is selected before admission only for the exact
built-in runtime/invoker and declared native capability; older images
and authored routes keep the ordinary stream. `7a248110` reads that
declared module capability through the existing explicit old-image
contract rather than dynamic attribute probing.

The deferred resident consumes presentation receipts without constructing
public preview messages or responses. After the first semantic receipt,
if the waiting-status schedule is no longer needed, subsequent
observations await the same owner task directly instead of spawning a
task per delta. That still consumes the exact FdLease receipt before
returning on cancellation. There is no additional poll authority or
new native lifecycle transition, and neither host nor shape ABI changes.

Real local SSE tests compared the full public and narrow resident streams
for success, protocol failure after partial output, and wall timeout after
partial output. Text and semantic observation order, terminal tool
content and failure evidence match; each retained preview can reconstruct
the exact partial prefix after shutdown. Successful resident streaming
does not invoke that materialization. Both poll projections reject the
same ticket after the other consumes it. The actual resident two-round
test observes lean receipts, no preview reads and the same owner task for
the subsequent delta and terminal. The public native-delta L1 projection
is independently compared with portable L1 for text and tool/commit
observations. Full and presentation cancellation/timeout join tests
exercise the same native pending-pull authority.

The exception-disabled build and 41 CTest cases passed. The existing
generated observation-slot relation and guarded model verify the shared
receipt credit, exact take, wake and joined abandonment; no topology
was added. Actual registry and compact TLC runs passed all 38 safe models
and rejected all 114 expected mutants. The 115 focused tests (8 skips)
and the two direct final parity cases passed. The architecture check
initially caught the capability probe at `2f5c6af3`; after replacing it,
all 22 architecture checks, formal inventory, compact formatting and
102-file mypy check passed. Both local full CI configurations covered
all four batches: 9,431 native passes (99 skipped), 8,620 portable passes
(910 skipped). Six batches ran on `2f5c6af3`; the two original core-a
runs were stopped after identifying the architecture failure and rerun
successfully on `7a248110`. The final CPython 3.12 package passed 88
HTTP and auxiliary cases (21 skipped); the preceding resident image with
the new facade passed 83 cases (26 skipped).

Standalone Memcheck freed all 334,096 allocations with zero errors.
Eleven integrated cases covered private resident generation, tool
round and context publication, complete/full versus presentation
comparison, timeout and cancellation. No invalid memory access was
observed. Unsuppressed process-wide losses are the known third-party
initialization stacks (2,600 definitely lost, zero indirectly lost,
1,264 possibly lost bytes).

After CI, four processes per version compared the preceding and final
complete CPython 3.12 packages on four physical CPU cores, reversing
order every other pair. The benchmark uses the real TurnExecutor
deferred-stream method, LLMRuntime and local HTTP/SSE native owner; the
presentation consumer counts updates without channel I/O. Each process
warms five requests and measures five groups. Units are microseconds;
p95 is the median of the process p95 measurements.

| SSE workload | Previous median / p95 | Presentation median / p95 |
| --- | ---: | ---: |
| 1 block, 4 fragments | 1796.55 / 2291.55 | 1607.53 / 2161.65 |
| 16 blocks, 4 fragments each | 7224.78 / 8020.10 | 4983.95 / 5676.10 |
| 64 blocks, 4 fragments each | 22920.78 / 24020.93 | 15171.54 / 16140.34 |
| 1 block, 128 fragments | 9127.30 / 10057.82 | 6108.85 / 6792.44 |

The measured median per-process p95 is lower by 5.7, 29.2, 32.8 and
32.5 percent respectively. Short-stream measurements overlap between
processes; they do not establish a stable small-stream speedup. The
longer streams improve without relying on a large commitment index.
This is a local presentation/program benchmark, not live-provider or
whole-service latency. Model-host and IR .text are unchanged (775,272
and 251,765 bytes); resident extension .text rises from 3,385,656 to
3,390,072 bytes. Hardware I-cache counters remain unavailable.

## Native settled batch series and aggregate stable budget facts

At `816eb70d`, the cold native table selection seals an immutable ordered
batch-series pin and the union of its already-computed admission facts
on the table owner. A warm selection reuses the same exact detached pin.
The request view carries that pin and extent; the preamble and any
continuity seed remain separate leading raw/wire batch values. The
admitted route inspects the aggregate settled facts, then the leading
and active/authored suffix, rather than traversing each settled batch.
Budget, retained opening and model-lane L synchronization consume the
series directly instead of converting a Python tuple of all batch
handles on each admission. The exact series seal and exact leading seals
admit the native L warm path; changed selections still compare constituent
batch identities to distinguish append from replacement. The existing
table-selection and left-publication lifecycles are unchanged.

The budget owner retains an immutable aggregate fact segment for the
exact series recipe. It references the constituent immutable fact blocks
and indexes their offsets, avoiding a duplicate fingerprint array.
Its cached recipe identity is weak, so it does not retain the original
history payload. On warm admission the stable aggregate is reused
without walking the settled blocks. Changed series rebuild the aggregate
using unchanged per-batch facts where possible. Prefix equality and
partial tails still compare the exact underlying fingerprints; aggregated
measurement preserves scoped instruction expiry, image/native-window
flags, and the first replay-guard error in the original segment order.
The model host SONAME is 11; the IR and shape module ABI remain unchanged.
Legacy batch tuples and older history selection receipts remain supported.

The actual native selected-history test compares the series and raw tuple
budget receipts, route admission, exact warm L token reuse, extension and
replacement with a retained prior selection. Image facts reject the same
route without materializing L. Real resident tests verify the series
handle reaching the budget converter and unchanged preamble/raw-versus-wire
ownership. The C++ budget driver compares every tail offset of a composed
prefix with the previous separated facts and checks both replay error
orders and owner lifetime (the recipe retains no payload after the pin
dies). The BudgetBookSafety model explicitly permits reuse only for the
same exact fact recipe: TLC explored 79,211 distinct states and rejected
the same-length alias mutant. The complete actual registry and compact
suites passed 38 safe models and detected 114 expected mutants.

The exception-disabled build, 41 CTest cases, 22 architecture checks,
102-file mypy check, compact formatting and formal inventory passed.
The initial focused suite passed 214 cases (8 skipped); the final owner
publication and aggregate path passed four final parity cases and the
full CI batches on `816eb70d`: 9,432 native passes (99 skipped),
8,620 portable passes (911 skipped). The new installed CPython 3.12
wheel passed 201 HTTP/history cases (21 skipped), and the preceding
ABI 10 wheel with the new facade passed 200 cases (22 skipped).

Standalone Memcheck freed all 47,136 budget driver allocations and all
334,105 history driver allocations, with zero errors in both. Eleven
integrated Memcheck tests exercised exact series selection, private
resident generation, tool and context publication, and Compact parity.
No invalid access was observed. Unsuppressed process-wide losses remain
the separately reproduced third-party initialization stacks (2,600
definite, zero indirect, 1,264 possible bytes).

Post-CI comparison alternated four processes per complete CPython 3.12
package, reversing version order every other pair on four physical CPU
cores. Each process selected actual native L1 turns once and warmed
eight requests. Each of five groups measured 30 fresh request views,
route admission, native budget and retained Generate preparation, and
the complete local L synchronization/Generate opening. Prepared streams
were closed without provider submission. Each settled batch contains
two fixed messages and R contains one message. Units are microseconds;
p95 is the median of process p95 measurements.

| Settled batches | Previous budget median / p95 | Series budget median / p95 | Previous total median / p95 | Series total median / p95 |
| --- | ---: | ---: | ---: | ---: |
| 1 | 51.20 / 56.46 | 57.56 / 67.89 | 83.09 / 91.61 | 92.57 / 110.93 |
| 64 | 76.36 / 92.48 | 52.57 / 68.55 | 112.49 / 137.40 | 85.96 / 115.27 |
| 1024 | 434.90 / 495.89 | 52.77 / 62.05 | 526.26 / 611.05 | 95.71 / 111.03 |

At 1024 settled batches (2048 messages), budget p95 fell 87.5 percent
and total admission p95 81.8 percent. The warm selected-series cost is
nearly independent of settled count in this workload. The initial
one-batch run was noisier on the new version; a balanced repeat yielded
budget median/p95 51.93/58.67 versus 51.61/59.89 and total median/p95
84.31/95.08 versus 84.18/98.82. No small-prefix speedup is claimed.
The benchmark has no changing L, authored continuity transformation,
provider I/O or channel delivery, so it does not establish the same
scaling for cold selection or live-provider latency. Model-host .text
grew from 775,272 to 793,832 bytes, resident extension .text from
3,390,072 to 3,404,664; IR .text is unchanged at 251,765. Hardware
I-cache counters remain unavailable.

## Native replay guard policy pin

At `8e87e350`, host ABI 12 accepts immutable route-policy pins for both
budget admission and the owned Compact successor path. The typed Portal
factory consumes the target binding, origin, accepted bindings, endpoint
aliases, thinking levels and effort-update capability. Native owns those
facts; a request carries the pin and two independent boolean check modes.
The bounded facade cache selects a pin only with the same validated
endpoint snapshot and exact registry binding tuple. A changed snapshot or
bindings constructs a new policy; endpoint retirement, registry pruning
and host shutdown release the cache. Already-issued immutable pins can
finish their own operation without observing a later policy.

The FF budget owner retains the pin for its synchronous check and refuses
a target endpoint mismatch before preparing the request. Effort checks
precede route checks, which precede payload checks; the original and
post-hook projections still have independent modes. The legacy JSON
decoder forwards the same check contract. There is no JSON policy parse
or set reconstruction on warm typed admission, and no change to the
independent shape/IR ABI or native state-machine topology.

The C++ budget driver compares typed and legacy receipts for malformed
payloads, effort/route incompatibility, aliases, Compact marker origins
and valid histories, including every route/payload mode and bad endpoint
or policy inputs. The Portal test checks cache reuse across validated
snapshots, replacement on registry and credential-reference changes,
immutable earlier pins, refusal codes and cache invalidation. The
existing runtime tests still prohibit portable replay scans and compare
real Compact requests against independent Python codecs, including
authored hooks and frozen history.

The exception-disabled build and 41 CTest cases passed, as did the 22
architecture checks, 102-file mypy contract check, compact formatting and
formal inventory. The actual Jacquard/TLC registry and Compact suites
passed 38 safe models and rejected 114 mutants. The focused suite passed
230 cases (8 skipped). The installed CPython 3.12 wheel passed 215 cases
(23 skipped); the previous ABI 11 image with the new facade passed five
replay cases and six real Compact parity cases, and skipped the new pin
test.

Final standalone Memcheck freed all 57,124 budget driver allocations,
with zero memory-access errors and zero bytes in use at exit. Five
integrated tests exercised typed policy ownership, private resident
HTTP/restore and tool rounds, and real Compact parity. All passed with
no invalid access. The unsuppressed process reported 2,664 definite,
zero indirect and 1,264 possible loss bytes: 2,600 in previously isolated
third-party import/initialization stacks, and 64 in glibc dynamic-loader
`resize_scopes` (also observed on an earlier native revision). This is
not a whole-process leak-free claim.

All four local CI batches passed on the exact business commit:
9,433 native passes (99 skipped) and 8,620 portable passes (912 skipped).

Post-CI, actual selected L1 histories and a single active user message
were admitted by the packaged CPython 3.12 path. Each process warmed
eight requests, then sampled five groups of 30. It compiled the route
guard, measured budget, prepared retained Generate, synchronized L and
opened a stream; the stream closed before any provider submission.
Four paired processes per variant were bound to separate physical CPU
cores, reversing variant order on alternate cores. The legacy and typed
columns use the same new native library with their respective facade
contracts; the prior library uses the legacy guard. The table reports
median process group means and median process p95, in microseconds.

| Bindings / settled batches | Guard contract | Budget median / p95 | Complete local opening median / p95 |
| --- | --- | ---: | ---: |
| 17 / 1 | Previous ABI 11 | 103.38 / 109.75 | 154.26 / 162.79 |
| 17 / 1 | ABI 12 legacy JSON | 102.50 / 109.03 | 152.61 / 161.82 |
| 17 / 1 | ABI 12 pin | 89.23 / 106.59 | 138.73 / 161.06 |
| 17 / 1024 | Previous ABI 11 | 105.70 / 111.88 | 168.54 / 178.73 |
| 17 / 1024 | ABI 12 legacy JSON | 103.17 / 109.66 | 164.23 / 173.35 |
| 17 / 1024 | ABI 12 pin | 88.98 / 98.90 | 154.24 / 164.84 |
| 1 / 1 | ABI 12 legacy JSON | 89.10 / 116.83 | 136.55 / 175.87 |
| 1 / 1 | ABI 12 pin | 78.92 / 85.39 | 124.54 / 134.36 |
| 1 / 1024 | ABI 12 legacy JSON | 90.52 / 97.43 | 149.88 / 160.17 |
| 1 / 1024 | ABI 12 pin | 81.44 / 89.43 | 139.27 / 153.07 |

For the stable 1,024-batch workload the typed route lowered budget p95
by about 10% with 17 bindings and 8% with one binding, compared with
the same library's legacy path. Complete opening p95 improved about 5%
and 4%, respectively. No claim is made about cold policy changes or
actual provider latency; the one-batch p95 varies noticeably between
runs. The model-host .text decreased from 793,832 to 787,560 bytes;
the resident extension .text grew from 3,404,664 to 3,409,656 bytes;
the IR remains 251,765. Hardware I-cache counters remain unavailable.

## Native typed budget request surface

At `12652163`, host ABI 13 adds a typed budget surface for a request
using an already resolved native policy, frozen or empty tools, and
only admitted facade-local metadata. The native budget lane consumes
the model hint, scope, request instructions, temperature and tool-choice
value directly. It combines them with the native policy, raw L/R facts
and tool pin, without serializing the facade's prompt/accounting metadata
or manufacturing a temporary Python request to select its suffix. An
authored suffix still enters as canonical IR message JSON, and an
unsealed authored preamble still follows the existing preamble contract.
An empty suffix requires neither a JSON parser nor a new message batch
or empty fact segment.

The owner constructs and validates the same sealed native Request
used by budget, retained Count, Describe and Generate. Facade-local
metadata is excluded from this explicitly projected surface; the
previous retained wire projection already stripped it before model
admission. Unpinned policies, inline tool definitions, unknown extension
metadata and older images retain the full compatibility envelope. The
common Compact slot attachment validates ascending positions, exact
message IDs, route/shape and sealed marker ownership on both paths.
No model shape/IR ABI or generated lifecycle topology changes.

The exception-disabled driver compares complete native request encoding
and observed budget receipts on authored inputs, verifies the same
empty suffix owner pin on repeat, and checks malformed JSON, conflicting
surface authority and invalid policy refusal. Portal tests explicitly
prohibit the old request-envelope encoder for retained surfaces, compare
receipts against the legacy representation including a 50 KB local
record, and verify invalid input and pre-admission legacy selection.
Direct native runtime tests assert the typed wire receipt at actual
retained HTTP/SSE admission with native L/R and tool pins. Real Compact
parity covers inline sealed output slots, malformed slot order and
legacy and typed receipts without reading opaque payloads in Python.

The initial focused suite passed 247 cases (8 skipped); final focused
tests of the last changes passed nine cases. The installed CPython 3.12
wheel passed 232 cases (23 skipped); the preceding host ABI 12 image with
the new facade passed eight cases (one new-feature skip). The
exception-disabled build, 41 CTest cases, 22 architecture checks,
102-file mypy check, compact formatting and formal inventory passed.
Actual Jacquard/TLC registry and Compact checks passed 38 safe models
and detected all 114 expected mutants.

Standalone Memcheck freed all 61,603 allocations with zero errors.
Five integrated private resident/HTTP/restore/tool/Compact and typed
surface tests passed without invalid memory access. The unsuppressed
process again reported 2,664 definite, zero indirect and 1,264 possible
loss bytes (2,600 in the previously isolated dependency initialization
stacks and 64 in glibc loader `resize_scopes`). These are reported
without a whole-process leak-free claim.

All four local CI batches passed on the exact business commit:
9,434 native passes (99 skipped), and 8,620 portable passes (913 skipped).

Post-CI packaged CPython 3.12 measurements created a real native L1
settled selection and native active user message, then prepared fresh
request facades on each sample. The stable preamble has one authored
message; tools are empty and the effective policy is pinned. The fixture
varies the number of settled two-message batches, the length of one
facade-local metadata string, and the presence of one authored developer
suffix. Eight warmups precede five groups of 30. Each sample includes
route admission, guard pin selection, budget and retained Generate
preparation, then native L synchronization and stream opening without
provider submission. Four processes per variant were bound to separate
physical cores, reversing variant order on alternate cores. The legacy
and typed columns use the same new library; the prior column uses the
ABI 12 library. All variants use the new facade and the same replay pin
contract. Units are microseconds; p95 is the median of process p95s.

| Settled batches / local bytes / authored suffix count | Guarded budget surface | Budget median / p95 | Complete local opening median / p95 |
| --- | --- | ---: | ---: |
| 1 / 0 / 0 | Previous ABI 12 | 60.55 / 66.69 | 102.88 / 113.09 |
| 1 / 0 / 0 | ABI 13 JSON | 61.14 / 66.49 | 102.49 / 109.81 |
| 1 / 0 / 0 | ABI 13 typed | 46.27 / 50.88 | 85.94 / 93.68 |
| 1024 / 0 / 0 | Previous ABI 12 | 64.80 / 70.55 | 119.60 / 130.75 |
| 1024 / 0 / 0 | ABI 13 JSON | 65.18 / 72.84 | 119.80 / 130.41 |
| 1024 / 0 / 0 | ABI 13 typed | 51.14 / 58.45 | 105.32 / 116.03 |
| 1024 / 8192 / 0 | Previous ABI 12 | 78.93 / 86.80 | 136.28 / 148.04 |
| 1024 / 8192 / 0 | ABI 13 JSON | 81.09 / 89.01 | 138.01 / 149.21 |
| 1024 / 8192 / 0 | ABI 13 typed | 49.23 / 54.50 | 101.35 / 108.67 |
| 1024 / 8192 / 1 | Previous ABI 12 | 102.83 / 109.77 | 169.81 / 179.14 |
| 1024 / 8192 / 1 | ABI 13 JSON | 102.42 / 112.41 | 168.44 / 183.34 |
| 1024 / 8192 / 1 | ABI 13 typed | 76.53 / 84.42 | 141.10 / 155.29 |

For 1,024 settled batches and an empty authored suffix, budget p95
decreased about 20% without the local metadata body and 39% with an
8 KiB body, compared with the same library's legacy route. Complete
opening p95 decreased about 11% and 27% respectively. With an authored
suffix the same local-metadata workload improves budget p95 about 25%.
These local benchmarks do not measure provider latency, cold policy
compilation or channel delivery. The model-host .text increased from
787,560 to 788,584 bytes and the resident from 3,409,656 to 3,414,392;
IR .text is unchanged at 251,765. Hardware I-cache counters remain
unavailable.

## Typed native usage-boundary profile and measured policy

At `f47d2805`, host ABI 14 accepts a typed profile consisting of the
live cache generation and exact endpoint configuration digest. The FF
budget owner constructs the partition from that profile and the actual
sealed policy (tool choice, thinking level and optional manual budget).
It no longer accepts a second Python encoding of those policy fields
on the typed path. The scope and endpoint remain separate owner keys.
Legacy opaque string boundaries remain in a distinct compatibility
namespace. Scope, tools, reasoning-context, instruction, exact
fingerprint and prefix checks retain their existing semantics.

The immutable measured usage prefix now owns its policy partition.
When provider settlement arrives, it combines that partition with the
then-live profile, rather than reading another operation's policy or
reconstructing the measured request. A live profile refresh therefore
keeps the prior publication semantics. The owned Compact successor
uses the same typed profile contract and derives the partition from its
native constructed request. No shape/IR ABI or generated lifecycle
topology changes.

The facade caches the existing configuration digest for a validated
immutable endpoint snapshot and exact current adapter and replay binding
facts. It never caches a mutable repository row as authority. Changed
snapshot, adapter or registry binding recomputes the digest, and refresh
clears the bounded cache. Numeric JSON type and signed-zero distinctions
are preserved instead of using Python numeric equality to alias two
different digest inputs. Unrecognized configuration value types select
the original digest, not an unproved cache hit. The exact adapter and
binding facts checked for a cache entry also supply its digest input.

C++ and Portal differential cases exercise both measured and inline
settlement, profile refresh, different digest/generation/scope,
tool choice, thinking level and manual budget, malformed profile,
legacy separation and preserved temperature/output-cap behavior.
Runtime tests verify the actual typed profile at resident HTTP/SSE and
Compact successor admission and compare usage receipts with their
portable prefix/partition reference.

The two guarded TLA+ data models now distinguish profile/policy
partition at usage publication and matching. BudgetBookSafety checked
304,581 distinct states, and UsagePrefixSafety checked 7,076. Three
new mutants (wrong partition, live rather than measured policy, and
another request's policy) were detected. The initial 60-second/128 MiB
budget model check timed out after expanding the state space; the
harness gives those two models 180 seconds/512 MiB without reducing the
bound. The complete actual registry and Compact suites then passed
38 safe models and detected 117 expected mutants.

The exception-disabled build, 41 CTest cases, 22 architecture checks,
102-file mypy check, compact formatting and inventory passed.
The focused suite passed 288 cases (8 skipped); the installed CPython
3.12 wheel passed 273 (23 skipped); the prior ABI 13 wheel with the
new facade passed ten cases (three new-feature skips).
All four local CI batches passed on the exact business commit:
9,437 native passes (99 skipped) and 8,620 portable passes (916 skipped).

Standalone Memcheck freed all 74,352 allocations with zero errors.
Seven integrated real resident HTTP/restore/tool/Compact and typed
usage/configuration tests passed without invalid access. Unsuppressed
process loss is again 2,664 definite, zero indirect and 1,264 possible
bytes in the previously identified dependency initialization and
glibc loader stacks, not a whole-process leak-free claim.

Post-CI measurements used packaged CPython 3.12 and real selected
native L1/active pins, with an existing usage boundary published from
the same request prefix and a new active user message following the
accepted reply. Each sample recreated the validated endpoint snapshot
and request facade, selected native route/guard, constructed the usage
boundary identity, measured budget and prepared retained Generate,
synchronized L and opened a stream without submitting to a provider.
The pinned effective policy and exact measured prefix were held
constant; all samples matched the boundary. Four processes per
variant ran on separate physical CPU cores with variant order reversed
on alternating cores. Each process warmed eight requests, then
measured five groups of 30. Legacy and typed variants use the same
ABI 14 library; the prior library uses the legacy boundary. All use
the same current facade and typed budget surface. Units are microseconds;
p95 is the median of each process p95.

| Settled batches / local metadata bytes | Boundary contract | Identity median / p95 | Budget median / p95 | Complete local opening median / p95 |
| --- | --- | ---: | ---: | ---: |
| 1 / 0 | Previous ABI 13 | 17.31 / 18.60 | 85.14 / 91.19 | 135.54 / 145.31 |
| 1 / 0 | ABI 14 JSON | 17.16 / 18.81 | 85.13 / 92.05 | 135.25 / 146.40 |
| 1 / 0 | ABI 14 typed | 5.82 / 6.54 | 75.72 / 82.97 | 125.83 / 137.33 |
| 1024 / 0 | Previous ABI 13 | 17.76 / 19.48 | 87.92 / 95.25 | 150.32 / 162.21 |
| 1024 / 0 | ABI 14 JSON | 17.75 / 19.21 | 88.62 / 96.46 | 150.50 / 163.15 |
| 1024 / 0 | ABI 14 typed | 6.21 / 6.93 | 80.90 / 89.23 | 144.75 / 156.94 |
| 1024 / 8192 | Previous ABI 13 | 18.22 / 20.24 | 90.54 / 99.48 | 154.36 / 166.87 |
| 1024 / 8192 | ABI 14 JSON | 18.02 / 20.10 | 90.70 / 100.32 | 154.07 / 167.79 |
| 1024 / 8192 | ABI 14 typed | 5.89 / 6.67 | 78.68 / 85.55 | 141.54 / 151.01 |

The warm identity p95 falls about 64–67% against the same library's
legacy path; complete opening p95 improves about 4–10%. This
does not measure cold configuration transitions, provider latency or
channel delivery. Model-host .text grows from 788,584 to 790,312;
resident extension .text decreases from 3,414,392 to 3,413,944;
IR remains 251,765 bytes. Hardware I-cache counters remain unavailable.

## First-success guidance belongs to the L1 publication owner

Business changes `fa8198ce`, `4fd9e6f7` and `ce802b29` preserve the
existing model-visible hint body and the exact invoked alias. Registry
compilation freezes each available, unbound signature and its rendered
body. Ordinary successful results without guidance do not query the
ledger. A guided result passes the immutable authored hint to the native
history owner, which checks the paired call and the published alias
index in the same prepare/publish operation. There is no separate
consumption flag, Python query or later mutation of the published body.
The generated turn-publication topology remains the sole transition
relation. Failed results, abandoned/stale candidates, and rollback leave
eligibility governed exclusively by retained successful L1 results;
native Compact removal of the last supporting record restores it.
Existing external memory implementations retain their exact original
base-port signatures through a separate optional ToolHintPublicationPort.
Old native images and portable owners preserve their explicit compatibility
projection. An initial all-batch run exposed a base-signature regression in
package completion delivery; the separate port fixed it without changing
third-party test doubles or weakening publication validation.

The new ToolHintPublicationSafety model explored 730 distinct states.
All four deliberately unsafe hint-effect variants produced the expected
counterexamples. The full generated-relation publication, history round,
cut, Compact run and model registry suites passed 46 positive models and
131 expected negative models. These are bounded properties of the
modeled guards and topology; runtime tests exercise the actual alias,
UTF-8 guidance, stale candidate, failure, rollback and Compact effects.

CTest passed 41/41 on the exception-disabled resident build. The
standalone table driver freed all 334,618 allocations under Memcheck
with zero errors. The final CPython 3.12 installed wheel passed 182
focused tests and the prior installed image passed 21 (one expected
new-feature skip). Domain mypy checked 102 sources; architecture checks
passed all 22 cases; formal inventory passed. Six integrated real
resident HTTP, restore, tool and hint-publication cases passed under
unsuppressed Memcheck, with no invalid accesses. Loss remains 2,664
bytes definite, zero indirect, 1,264 possible in the previously
identified third-party and loader stacks. The integrated process is
not claimed wholly leak-free.

All four local CI batches are green on the final business commit in
both configurations: 9,438 native passes (99 skipped) and 8,620
portable passes (917 skipped). The parallel native bunshin-a pass
initially observed one abort in the HTTP bridge cancellation fixture
(which this migration did not modify). The isolated case passed its
first rerun and 20 consecutive repetitions; the entire native
bunshin-a batch then passed 1,879 cases (30 skipped). The cause of the
initial abort was not established. This is not a claim that the
fixture or the transport is free of timing-sensitive faults.

Post-CI publication-only measurements used the installed CPython 3.12
images with the final common facade, real native L1 owners, and an
identical active call. Each sample replaces only R before timing. Four
processes pinned to different physical cores each warmed eight samples
and measured five groups of 30, reversing variant order on alternating
cores. Legacy measures the former success lookup and per-first-result
rendering on the same library; the prior image uses that same legacy
path. The typed measurement starts after the caller has supplied the
immutable catalog hint; this is not a whole-turn or network benchmark.
Times are microseconds; reported p95 is the median of process p95s.

| Settled batches | Alias | Publication path | Median / p95 |
| ---: | --- | --- | ---: |
| 1 | first | Previous image | 29.63 / 32.06 |
| 1 | first | Current legacy | 29.99 / 32.44 |
| 1 | first | Native owner hint | 22.59 / 24.52 |
| 1 | retained | Previous image | 22.82 / 25.65 |
| 1 | retained | Current legacy | 22.64 / 24.83 |
| 1 | retained | Native owner hint | 22.30 / 24.43 |
| 1024 | first | Previous image | 30.15 / 32.06 |
| 1024 | first | Current legacy | 29.73 / 32.32 |
| 1024 | first | Native owner hint | 22.28 / 24.72 |
| 1024 | retained | Previous image | 22.16 / 24.48 |
| 1024 | retained | Current legacy | 21.96 / 23.71 |
| 1024 | retained | Native owner hint | 22.11 / 23.91 |

First-success publication p95 falls 24.4% and 23.5% against the
same library's legacy path; already-retained success is essentially
neutral. The native index preserves bounded latency independent of
these L sizes. Resident extension .text grows 8,192 bytes (3,413,944
to 3,422,136); model host 790,312 and IR 251,765 bytes are unchanged.
Hardware I-cache counters remain unavailable; no I-cache speedup is
inferred from this measurement.

## Typed authored tool-result boundary

Business commit `16ce304e` adds `HISTORY_TYPED_TOOL_RESULT_ENABLED`.
Fixed result strings, ok, effect enum, replay identity, typed snapshot
references and optional success guidance enter the native history owner
as owning values through Portal. Only the two open structured/context
objects carry JSON. Old installed images select the canonical whole
result compatibility entry before preparation. The typed owner never
retries a refusal via that entry. Both converge on the same generated
publication relation, exact pending-call and alias guards, epoch fence,
reference pin, and rollback proof. No new state machine was introduced.

Native admission preserves the prior aggregate 128 MiB ASCII-encoded
byte, 2M-node and 128-depth limits. The usual scalar path admits with a
conservative bound; only near the byte limit does it count the exact
escaped extent without allocating a JSON envelope. Both open objects
share the node limit and charge the old envelope's surrounding depth.
Native tests exercise exact bytes at/over the limit including escaped
control characters, Unicode, two references, effect and open objects;
combined object node overflow, depth edge, invalid UTF-8, reference
identity, enum, JSON syntax, duplicate keys and numeric-range refusal.
Python differential tests compare both inputs on the same owner for
all effects, hint, metadata, Unicode, typed references and rollback;
malformed values preserve refusal kind and leave no publication.
The ordinary scalar publication succeeds with JSON dumps/loads patched
to fail. The full result serde functions are forbidden during the
native/portable parity test, even with open fields present.

The exception-disabled build passed 41/41 CTest targets, including
compiled native table admission. Focused source tests passed 183;
the preceding installed image passed 23 with one expected feature
skip. Mypy checked 102 sources; architecture tests passed 22; formal
inventory passed. Existing generated publication, history round/cut,
Compact run and model registry checks were rerun: 46 positive and 131
expected mutant counterexamples passed. The standalone table Memcheck
freed all 336,989 allocations (263,386,944 bytes cumulatively allocated,
including large-boundary negative cases) with zero errors.

Full local CI on the exact business commit passed all four batches in
both configurations: 9,439 native passes (99 skipped), 8,620 portable
passes (918 skipped). The installed CPython 3.12 wheel passed all 183
focused tests. Eight integrated native HTTP/restore/tool and result
publication tests passed under Memcheck. Unsuppressed process loss
remains 2,664 bytes definite, zero indirect and 1,264 possible, in the
previously identified dependency and glibc loader stacks; no invalid
memory accesses were reported. This is not a whole-process leak-free
claim.

Publication-only timings used the installed CPython 3.12 images and
identical final facade. Each sample replaced only R before timing; L
had 1 or 1024 settled batches. Four processes on distinct physical
cores each warmed eight calls, then measured five groups of 30,
reversing variant order on alternating cores. Scalar is a routine
four-byte success; large is an 8192-byte ASCII body; open includes a
Unicode body, two open objects, a snapshot reference, replay identity,
effect and first-success hint. Warmup checks exact published results.
Previous uses the preceding image; legacy and typed use the same new
image, differing only in the authored input boundary. Units are
microseconds; median and p95 are medians across the four processes.

| Settled batches | Result profile | Previous median / p95 | Current legacy median / p95 | Typed median / p95 |
| ---: | --- | ---: | ---: | ---: |
| 1 | scalar | 22.19 / 24.58 | 22.27 / 24.62 | 12.99 / 14.65 |
| 1 | large | 40.57 / 43.92 | 41.53 / 44.66 | 18.80 / 20.40 |
| 1 | open | 114.19 / 121.14 | 113.70 / 121.92 | 87.36 / 91.66 |
| 1024 | scalar | 21.56 / 24.24 | 21.74 / 24.12 | 12.78 / 14.40 |
| 1024 | large | 40.92 / 44.79 | 42.15 / 49.17 | 19.04 / 20.26 |
| 1024 | open | 113.47 / 119.65 | 118.34 / 129.60 | 86.85 / 94.18 |

Compared with the same-image legacy path, p95 improves 40% for routine
results, 54–59% for 8192-byte bodies, and 25–27% with open fields.
These are local publication measurements, not provider/tool execution
or end-to-end turn latency. Resident .text increases from 3,422,136 to
3,436,408; IR from 251,765 to 256,629; model host remains 790,312 bytes.
No hardware I-cache counters were available.

## Native model-switch control history selection

Business commits `e32115e1` and `222b52e5` add the optional exact control-selection
receipt to the settled table owner. The ordinary frozen batch/series is
reused when the unfiltered closed epoch and token are current, selected
record count equals the current table count and settled visibility has
not omitted a next-user-scoped instruction. Handoff evidence and
nonempty unbound reasoning are accumulated while the immutable batch
and series are built. Warm control reads do not visit message bodies.
Native Compact standalone seed placement reuses the existing pinned
seed contract and its exact `conversation_continuity` compatibility
reader. No second publication authority or new lifecycle machine exists.

The first integrated implementation used the ordinary empty budget scope.
Its long-history measurement still rebuilt native stable facts because
Book intentionally does not store empty-scope recipes. The correction
uses separate reserved history and fixed-only budget scopes with empty
usage boundary keys. On a repeated exact advice, both full measures
report zero prepared stable messages after the first measurement; fixed
measurement cannot evict the historical recipe. Control scopes never
retain a generation or usage prefix.

Core constructs fixed control fragments using the native memory pack,
then takes the exact history selection and reads the tool surface. The
optional `NativeSwitchPrompt` retains the original fixed message shell
and a cold reader so arbitrary Python message/tool hooks and unsupported
source projections preserve their original contracts. Native advice
uses an explicitly read-only budget compilation, with no retained
Generate/Aux input or provider Count. Incompatible opaque replay or
effort binding is an advisory answer, not a generation admission or a
reason to materialize the frozen batch. The fixed-only capacity check
remains exact. Active records, visible scoped instructions, anchored
continuity or other unsupported native projections still take the
explicit compatibility reader before admission; this is not a claim
that every control source has been migrated.

`ControlSelectionSafety` extends the generated TurnPublication relation;
177,527 distinct states passed. Mutants omitting the active count,
scoped visibility, epoch, input filter or token guard each produced the
expected counterexample. The complete rerun of publication, history
round/cut, Compact run and model registry checks passed 47 positive
models and 136 expected mutant counterexamples. The new native driver
also checks selected-token staleness and active-only warm selection
refusal in the actual table.

Direct CPython parity covers empty/ordinary L, opaque replay, unbound
reasoning, continuity-only history, installed native Compact seed and
effort markers across same and cross-model targets. It compares the
actual Core control surface and rejects Python record reads, selected
materialization, compatibility request construction and provider Count
on the admitted native path. Same-model capacity pressure and fixed
prompt overflow are covered, as are explicit arbitrary hook fallback
and unchanged settings. The exception-disabled resident build passed
all 41 CTest targets; focused tests passed 294 including architecture
checks. Contract mypy checked 102 sources and formal inventory passed.
The prior installed image passed 135 tests (two expected feature skips).
Standalone unsuppressed Memcheck freed all 336,989 allocations with
zero errors.

Both the initial and corrected business commits passed all four local
CI batches in each
configuration: 9,441 native passes (99 skipped), 8,620 portable passes
(920 skipped). The installed CPython 3.12 wheel passed 311 focused tests.
Six integrated real control, history publication, resident HTTP, restore
and tool-round cases passed under Memcheck, with no invalid accesses.
Unsuppressed process loss remains 2,664 definite, zero indirect and
1,264 possible bytes in the previously identified dependency and glibc
loader stacks; this is not a whole-process leak-free claim.

Post-CI measurements used CPython 3.12 installed images and the same
final Python facade for all variants. Each sample performs complete
Core model-switch advice (fixed prompt and tool capture, historical
selection or compatibility materialization, policy, capacity and replay
check) for a different model, without provider I/O. The ordinary profile
has two 224-ish-byte text messages per settled record; the opaque profile
has a text user contribution and a bound Responses replay per record.
Four processes on distinct physical cores warmed eight calls and measured
five groups of 20; variant order was reversed on alternating cores. Each
call verifies advice parity. Units are microseconds; p95 is median of
process p95s.

| Settled batches | History | Previous median / p95 | Current legacy median / p95 | Native median / p95 |
| ---: | --- | ---: | ---: | ---: |
| 1 | plain | 736.23 / 794.72 | 732.82 / 784.52 | 646.39 / 681.59 |
| 1 | opaque | 745.79 / 781.28 | 758.82 / 827.03 | 662.13 / 711.09 |
| 1024 | plain | 110793.95 / 132877.13 | 110944.49 / 133914.68 | 659.05 / 725.95 |
| 1024 | opaque | 159906.41 / 180018.76 | 159238.18 / 179554.74 | 665.15 / 693.64 |

Before separate recipe keys, the same 1024-batch native control path
measured p95 16,270.77 / 21,260.10 us. Corrected warm p95 is 725.95 /
693.64 us, approximately 184x / 259x faster than the same-image legacy
path and nearly independent of the measured L extent. This is local
read-only model-switch advice, not end-to-end generation latency or
cold selection/replacement. Resident .text increases from 3,436,408 to
3,441,208 bytes; IR remains 256,629 and model host 790,312 bytes.
No hardware I-cache counter evidence was available.

## Authored tool stagnation digest stream

Business commit `c38485c3` adds `TURN_STAGNATION_AUTHORED_ENABLED`.
The native guard takes the fixed signature fields and the fixed default
result fields directly through Portal. Python only canonicalizes the
open argument and structured fragments, preserving the portable
normalization of noisy keys, tuple/list distinction and Python numeric
lexemes. Arbitrary extension payloads retain their exact canonical
bytes (the native consumer treats these as authored fragments, not a
JSON schema decoder). The common payload never constructs a complete
Python serialized result. The native writer streams exact ASCII JSON
escapes into a reused EVP SHA-256 context and bounded stack buffer.
SSE2 classifies long ordinary ASCII spans without reading beyond the
input; scalar tails and non-SSE2 builds use the same escaping contract.
UTF-8 and Python surrogatepass strings retain the exact prior digest.
Digest failure returns an explicit refusal before publishing a stamp;
no legacy retry is allowed. Earlier images and the portable guard
retain their explicit prehashed path. Existing ring policy, matched
signature window, immediate-repeat advisory and turn lifecycle are
unchanged; no new state machine was introduced.

The native C++ driver compares known Python digest pairs, embedded NUL,
Unicode/surrogate, nonfinite numeric spelling supplied by the facade,
long direct spans, extension bytes and rejection followed by exact
reuse. Python parity exercises hundreds of deterministic Unicode and
SIMD boundary cases, mixed prehashed/typed observations, open-value
noise and numeric rules and arbitrary extension shapes. The actual
native HTTP -> accepted IR -> decorated tool -> history result fixture
forbids both Python whole-digest helpers and requires one native
observation. The exception-disabled build passed 41 CTest targets;
focused source tests passed 45 and the final guard test group passed
14. The non-SSE2 scalar driver passed. Domain mypy checked 102 sources;
formal inventory passed. The preceding installed image passed 21
focused cases with two expected feature skips.

Standalone unsuppressed Memcheck freed all 611,004 guard allocations
and all 336,989 history-driver allocations, with zero errors. The
former includes 90,000 generated observation batches over 30 policies;
the latter exercises the exact native publication limits.

The ASan/UBSan standalone guard also exited successfully. Actual TLC
checking for turn program, publication, history round, history cut,
compact run and model registry passed 51 safe configurations and
rejected 145 expected mutants. All eight local CI batches completed:
9,443 native and 8,620 portable tests passed, with 99 and 922 expected
skips respectively and no failures. The exact CPython 3.12 wheel
installation passed 171 targeted tests. Six integrated HTTP, restore,
guard and model-switch cases under Memcheck passed with no invalid
access reports; the process still reports 2,664 definitely lost bytes,
zero indirectly lost, and 1,264 possibly lost in CPython/extension and
loader stacks. This is not a claim that the entire process is leak-free.

Packaged CPython 3.12 local digest observation benchmark, from authored
values through the decoded verdict: four pinned cores (2–5), reversed
mode order on alternating cores, eight warmups, five groups of 200
samples per core, fresh text constructed outside the timed interval.
Each cell is the median across four runs of the grouped mean median /
sample p95, in microseconds. Previous is the prior packaged resident;
legacy uses the prehashed path of the new resident; native uses the
new authored path. These are local observation costs, not end-to-end
turn latency.

| Payload | Previous | Legacy | Native |
| --- | ---: | ---: | ---: |
| Scalar | 8.96 / 10.42 | 9.16 / 9.90 | 5.14 / 6.36 |
| 8 KiB ASCII | 27.72 / 29.52 | 27.78 / 29.25 | 9.74 / 10.31 |
| Unicode | 45.76 / 47.73 | 45.85 / 48.35 | 48.22 / 48.90 |
| Structured | 26.12 / 27.54 | 19.57 / 26.46 | 24.30 / 25.65 |
| Extension | 14.32 / 15.32 | 14.37 / 15.37 | 13.93 / 14.68 |

The ordinary ASCII path improves substantially; the Unicode workload
is slightly slower and structured/extension tail changes are modest.
The resident ELF `.text` grows from 3,441,208 to 3,458,680 bytes
(+17,472); model host (790,312) and IR (256,629) are unchanged.
No hardware I-cache counters were collected.

## Accepted native tool signature ownership

Business commit `56ca236b` adds `TURN_STAGNATION_ACCEPTED_ENABLED`.
The guard's typed observation carries the exact accepted response seal,
part index and call identity; Python no longer thaws/serializes native
tool arguments for stagnation. The immutable Facade call is still read as
before for decorators and actual execution. The call-sequence receipt
proves exact cache identity; a separately authored call, even if equal
in value, remains on the authored compatibility contract. An invalid
locator refuses without a stamp or fallback. The native writer orders
UTF-8 keys in code-point order without modifying the ordered input,
renders exact signed/unsigned and shortest round-trip Python float
lexemes, and streams strings, arrays and objects into the existing EVP
digest. Small key orders use a stack array; large/nested objects share
the guard-owned numeric scratch, with disjoint recursion offsets and a
retained capacity limit of 16,384 indices. No new lifecycle relation or
state machine is introduced.

The exception-disabled C++ driver exercises exact native pin lookup,
wrong part and identity refusal, subsequent observation, and known
Python signature/fingerprint bytes. The Python oracle supplied more
than 8,000 finite random and boundary floats, nested arrays/objects,
Unicode key ordering, 64-bit integer limits and wide/nested object
scratch (including a 16,400-key object). The real HTTP/accepted pin/
decorated tool/result fixture forbids both authored and prehashed
signature paths while comparing the actual native observation against
an independent portable digest window. The standalone and minimal
non-IR driver passed; all 41 CTest targets passed; 76 focused source and
architecture tests passed. Domain mypy checked 102 files and generated
formal inventory matched. Actual turn program and turn publication
TLC checks passed nine safe configurations and found all 24 expected
mutant counterexamples. Standalone Memcheck freed all 611,061
allocations with zero errors; ASan/UBSan exited successfully.

The exact CPython 3.12 wheel passed 74 focused runtime tests, with one
expected skip because an installed wheel does not contain the standalone
test executable. Two real HTTP round cases under default-allocator
CPython 3.13 Memcheck passed with no invalid accesses; the full-process
leak summary exactly matches the preceding tranche (2,664 definite,
zero indirect, 1,264 possible bytes, from extension/loader exit stacks).
The separate `PYTHONMALLOC=malloc` diagnostic also passed the two
cases with no invalid accesses but reports 4,623,169 definite, 64 indirect
and 2,428,944 possible bytes in process exit allocations; it is not
comparable to the default-allocator result. CPython 3.12 import-only
default-allocator comparisons of the two installed wheels both report
zero definite/indirect/possible loss. With `PYTHONMALLOC=malloc`,
the import-only reports 65,493 vs 65,566 definitely lost bytes and
104 possible bytes in both. The allocation stack diff contains one
additional 73-byte name from `PyModule_AddIntConstant` for the new
feature marker; no guard observation/digest frames are reported.
This is not a whole-process leak-free claim.

The packaged resident ELF `.text` grows from 3,458,680 to 3,481,400
bytes (+22,720); model host and IR sizes are unchanged (790,312 and
256,629 bytes). No hardware I-cache counters were collected.

The additional full Python-oracle fixture also passed ASan/UBSan and
unsuppressed Memcheck (49,618 allocations, all freed, zero errors).
All eight local CI batches completed with 9,444 native and 8,620
portable passes, 99 and 923 expected skips, and zero failures. The
first archive-only CI checkout lacked Git metadata, producing 17
input-binding/verifier failures in each Bunshin-B batch. Both complete
batches were rerun from a detached Git worktree at the exact business
commit and passed; the initial logs are retained separately.

Packaged CPython 3.12 observation benchmark captures the exact admitted
call pin from the real HTTP round (43 JSON characters of arguments),
then compares the previous authored observation, the new image's
authored compatibility path, and its direct native pin path. The timed
interval includes the old facade argument thaw and canonical serialization
where applicable, Portal transfer, native digest and verdict decoding.
Fresh result text is allocated before timing. Four separate pinned cores
(2–5) reverse mode/image order; each uses eight warmups and five groups
of 1,000 samples per result size. These measurements are the median of
four grouped-mean medians / per-run p95, in microseconds. The first
contended benchmark was preserved separately; the following run began
after the local CI and integrated Memcheck completed.

| Result payload | Previous authored | Current authored | Current accepted |
| --- | ---: | ---: | ---: |
| Scalar | 4.98 / 5.11 | 5.04 / 5.20 | 2.17 / 2.27 |
| 8 KiB ASCII | 9.25 / 9.53 | 9.23 / 9.48 | 6.29 / 6.43 |

Direct pin observation reduces the previous-image p95 by roughly 56%
and 33% for these two local workloads. No claim is made about whole-turn
latency, arbitrary argument sizes or hardware instruction-cache effects.

## Physical active R message leaves

Business commit `4dd997bd` replaces the physical Turn's single
contiguous IR batch with a detached immutable `MessageSeries`.
Its exact sealed message leaves are retained by an immutable descriptor
vector of prefix ends. Synchronous iterators traverse leaves without
repeated random lookup. A common append shares every preceding leaf
and seals only the new messages. A round snapshot shares its immutable
prefix and seals its current draft once for that revision. Context
append, tool result, exact rollback, metadata-only publication, draft
advance, discard, ordinary close and compact suffix use the same
detached ownership. Partial boundary leaves are resealed to avoid
keeping retired payload alive merely through a retained slice. The
projection/compact reader resolves the original leaf pins, and frozen
proof validation skips the exact shared prefix before comparing any
changed content. Compatibility encoding still emits the original
ordered messages directly; it does not construct a flat batch first.
The model-facing active projection remains contiguous. The descriptor
index, protocol, reference and visibility scans are not claimed to be
incremental.

No new state machine, Python ABI, model image ABI or IR library ABI is
introduced. The existing generated TurnPublication and HistoryRound
admission/retirement relations still own the lifecycle. The no-exception
driver now checks address identity across common appends, draft advance,
rollback and normal closure; iterator boundary arithmetic and reverse
traversal; typed invalid ranges/new values; partial-leaf destruction;
retained exact leaf identity and immutable old snapshots. The Python
differential fixture runs 32 mixed user/tool rounds and repeated rollback
with Unicode and large result bodies, retaining detached old record
pins. 250 targeted source/architecture tests passed. The exact final
native no-exception build passed all 41 CTest targets; mypy checked 102
sources. Generated inventory and actual TLC for turn publication,
history round, history cut and compact run passed.

The TLC checks covered 12 safe configurations and all 23 expected
mutant counterexamples. The exact standalone Memcheck freed all
339,123 allocations with zero errors; the UBSan driver exited
successfully. Three real HTTP/segmented-round cases under integrated
default-allocator CPython Memcheck passed without invalid accesses.
The exit leak summary is unchanged from the previous tranche:
2,664 definite, zero indirect and 1,264 possible bytes in preexisting
third-party and loader stacks; this is not a whole-process leak-free
claim. The installed CPython 3.12 wheel passed 211 focused tests.
All eight local CI batches passed (9,445 native, 8,620 portable; 99
and 924 expected skips respectively, zero failures).

The packaged resident ELF `.text` grows by 1,536 bytes, from
3,481,400 to 3,482,936. Model host (790,312) and IR (256,629) are
unchanged. No hardware I-cache counters were collected.

The packaged CPython 3.12 benchmark
`history/benchmark_right_leaves.py` compares identical Portal
prepare/publish operations on the preceding and current images,
excluding base loading, streamed assistant setup, and the final
explicit transcript read. The flat tool profile captures rollback;
the flat context profile appends one 64-byte message; segmented context
first builds the prior record through individual appends and measures
a growing suffix of 41 more appends. Four independently pinned cores
(2–5) reverse image order, with eight warmups and 41 samples each.
The table reports the median across four runs of their per-run median
and nearest-rank p95, in microseconds.

| Profile | Prior R messages × bytes | Previous median / p95 | Current median / p95 |
| --- | ---: | ---: | ---: |
| Flat tool | 16 × 64 | 5.81 / 6.30 | 3.12 / 3.32 |
| Flat tool | 256 × 1,024 | 91.55 / 113.02 | 21.47 / 24.00 |
| Flat tool | 512 × 8,192 | 1,317.86 / 1,538.62 | 116.97 / 167.73 |
| Flat context | 256 × 1,024 | 80.36 / 99.22 | 36.28 / 38.39 |
| Flat context | 512 × 8,192 | 794.37 / 981.24 | 85.79 / 98.99 |
| Segmented context | 128 × 1,024 | 37.87 / 45.71 | 16.17 / 18.18 |
| Segmented context | 256 × 64 | 54.89 / 58.89 | 25.68 / 27.81 |

The 512-message large-payload tool and context publication p95s
decrease by about 89% and 90% respectively. The genuinely segmented
workloads also improve despite descriptor copying. These measurements
cover physical record mutation, not the model-facing projection,
whole-turn latency, or peak process memory.

## Model-facing active R ranges and independent wire cache

Business commit `7affb74f` introduces the typed sealed `ir::ActiveInput`
for complete persistent model-facing active ranges. History projects
visible runs by exact raw leaf identity, selected extent and first-user
region. Appending to a physical record carries just the shared-prefix
projection evidence. Each new receipt owns the original projected run
pins, not a flattened active record. Stale, substituted or incompatible
inputs refuse; detached earlier receipts remain valid. A changed draft
or visibility run receives a separate seal. The Python-facing handle
remains opaque and the previous contiguous-batch reader remains an
explicit old-image path.

The native budget owner retains exact range facts separately from L;
an appended range fingerprints only its changed messages. The count
and generation receipts also retain the exact measured active seal,
and reject a different seal even if its content is equal. Native L
admission checks active IDs for overlap. The retained count layout
can compose a cold leading range inventory without copying either
L or R messages. The request order is leading L/detached input,
active ranges and authored tail; native compact successor construction
preserves that order while concatenating owning ranges.

Each model image separately caches the leading projection and its
active-prefix wire state. Exact R hits or extensions retain earlier
wire chunks, while an interior replacement rebuilds R from the
unchanged leading state. Failed or inspection-only projections cannot
displace a successfully encoded cache. Shape image ABI 17 retains
the exception-mode bit; IR soname 17 and host soname 15 protect the
new request and seed layout from incompatible images. No new state
machine was created.

The no-exception history driver checks projected range identity
across append, draft replacement and earlier detached receipts. The
left/count driver verifies exact seed substitution refusal, L ID
overlap and retained projection order. The Python oracle exercises
growing R with retained usage boundaries and old receipts. The real
libcurl projection driver tests all four shape images against the
Python codecs: exact wire on repeated/rolled-back requests, shared
L and R upload chunks on append, L reuse on a changed R, and no
HTTP admission or cache replacement on a rejected run. Each test
reuses over 450,000 wire bytes for a warm unchanged R or append,
and seals under 10,000 new bytes. The end-to-end provider count
fixture exercises retained active pins on both ordinary and L/R
layouts without Python request re-encoding.

304 initial targeted tests passed. The exact final build passed 41
CTest targets and 208 focused model/auxiliary/budget/history tests
with eight configuration skips. Domain mypy checked 102 files,
and formal inventory matched. Actual TLC for turn program,
publication, round, compact-run and model-registry relations passed
49 safe configurations and all 143 expected mutants.

Standalone unsuppressed Memcheck freed all 339,168 history-driver
allocations and all 1,104 left/count-driver allocations, with zero
errors. Both UBSan drivers passed. Four integrated HTTP, retained
provider count and active usage cases passed under default-allocator
CPython Memcheck with no invalid accesses. The exit summary matched
the previous process exactly (2,664 definitely lost, zero indirectly
lost, 1,264 possibly lost bytes from preexisting extension/loader
stacks). This is not a whole-process leak-free claim. The exact
installed CPython 3.12 wheel passed 213 focused tests. All eight local
CI batches passed: 9,450 native and 8,620 portable, with 99 and 929
expected skips respectively, zero failures.

Packaged ELF `.text` sizes (previous -> current): resident
3,482,936 -> 3,498,424; model host 790,312 -> 805,672; IR
256,629 -> 259,125; Completion shape 279,254 -> 283,766;
Anthropic 299,445 -> 310,005; Responses 368,453 -> 377,253;
Interactions 314,213 -> 319,333 bytes. No hardware I-cache counters
were collected.

The packaged CPython 3.12 benchmark
`history/benchmark_active_series.py` compares identical growing active
records in the previous and current images. The flat cases begin with
one restored contiguous leaf; segmented cases create the initial
record through individual native appends. Each sample appends one
64-byte authored user message outside timing, reads the raw record
identity outside timing, then measures active projection, the first
budget measurement for the new exact record, and a second warm budget
measurement. Each run uses eight warmups and 41 samples; four pinned
cores (2–5) reverse image order. The final explicit portable budget
oracle agrees, and the native view does not materialize during timing.
Cells are median across four runs of per-run median / nearest-rank
p95, in microseconds.

| Prior R | Projection previous | Projection current | Budget previous | Budget current | Warm budget previous | Warm budget current |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Flat 16 × 64 | 14.16 / 18.65 | 10.77 / 12.61 | 160.62 / 206.84 | 47.93 / 53.89 | 30.71 / 33.94 | 31.09 / 33.78 |
| Flat 256 × 1,024 | 99.52 / 120.27 | 24.27 / 27.31 | 1,816.39 / 1,876.89 | 49.80 / 59.10 | 42.80 / 50.20 | 31.52 / 34.31 |
| Flat 512 × 8,192 | 653.36 / 719.37 | 40.55 / 44.93 | 17,490.81 / 18,451.89 | 52.13 / 59.53 | 88.33 / 101.40 | 32.61 / 35.07 |
| Segmented 128 × 1,024 | 50.81 / 61.63 | 22.64 / 29.15 | 968.90 / 1,027.62 | 55.17 / 63.47 | 37.54 / 46.91 | 35.03 / 37.98 |
| Segmented 256 × 64 | 58.22 / 66.57 | 32.85 / 40.39 | 794.50 / 847.30 | 60.14 / 66.36 | 36.91 / 47.94 | 36.78 / 39.06 |

For the large restored R the local first budget p95 after append falls
from 18.45 ms to 59.53 microseconds; its projection p95 falls from
719.37 to 44.93 microseconds. Genuinely segmented warm workloads also
improve, without claiming constant-time metadata/index scans. These
are separate local stage timings, not whole-turn/provider latency or
peak process memory measurements.

## Native tool-loop finalization owner

Source commit `3cd9f37a` joins a typed tool-loop recommendation only after
the exact recorded invocation. The Jacquard ToolLoopMode retains the
terminal policy independently of the generated TurnProgram phase.
The guarded TurnProgramSafety model proves that another batch cannot be
accepted during finalization and that the mode cannot be reset by later
rounds. Actual TLC (pinned jar) checked five safe configurations and
eleven expected mutants in the foreground/turn-program suite, including
the new finalization-batch and reset mutants. Generated-relation checks
matched both the new mode and existing phase. Domain mypy checked 102
source files and formal inventory matched.

Eight actual bridge cases cover typed and JSON notices, a later result
advising continuation, provider compaction with a consumed attempt,
normal reply and an inconsistent accepted batch. The refusal preserves an
uncertain schema diagnostic and does not submit another Invoke. Four
loopback HTTP cases retain the accepted result pin and compare the real
one-result stagnation policy with the ordinary answer path. The real
stagnation mode proves the request includes the finalization directive.
The preexisting Completion request-local instruction compatibility policy
is explicitly visible in that source image; its native shape encoding
is separate work, not lost business behavior.

The exact build passed all 41 CTest targets. The packaged CPython 3.12
wheel passed 175 installed-image tests (standalone developer executables
are not shipped or counted in this check). All eight local CI batches
passed: 9,460 native and 8,620 portable, with 99 and 939 expected skips
respectively, zero failures.

Unsuppressed standalone resident Memcheck freed all 395 allocations, no
errors. Twelve integrated native bridge/HTTP cases ran under CPython
Memcheck with no invalid memory accesses. The process-exit heap summary
retains 2,544 definitely lost, zero indirectly lost and 1,384 possibly
lost bytes; the definite stacks are third-party extension/loader
allocations, not a whole-process leak-free result. Packaged resident
ELF .text was 3,498,424 -> 3,500,536 bytes. No I-cache count or latency
improvement is claimed for this scalar business-owner change.

## Native request-local root instructions

Source commit `00a2d5ce` adds the bound shape instruction option and a
separate amendable Completion wire head lane. Four-shape loopback tests
verify cold, L/R/active input, instruction change/removal, empty and
multi-part leading system cases, whitespace, Unicode, and absence of
submission under missing policy authority. Actual uploaded bytes agree
with the portable codecs; generation count matches the portable
operation-specific request, and Responses compact omits generation
instructions. Warm large projections reuse over 1 MB of sealed bytes
and seal under 10 KB per request. The real stagnation HTTP cases now
accept the final response through the native model service.

The no-exceptions image build passed all 41 CTest targets, 44 projection
tests, 137 runtime/model/history tests with one expected configuration
skip, and 87 auxiliary/count/ABI tests with eight expected skips.
Domain mypy checked 102 files. Actual TLC for the unchanged model
registry suite passed 35 safe configurations and 113 expected mutants.
The installed CPython 3.12 image passed 200 tests with one expected
configuration skip. All eight local CI batches passed: 9,474 native
and 8,620 portable, with 99 and 953 expected skips respectively.

Four unsuppressed standalone Memcheck runs (all shapes, split root
instruction seam cases) freed all allocations: 20,348; 20,768; 22,000;
and 20,649, zero errors. Two integrated native stagnation HTTP cases
passed default-allocator CPython Memcheck with zero invalid accesses.
The exit summary retained 2,664 definitely lost and 1,264 possibly lost
bytes, zero indirectly lost; same preexisting extension/loader report
as earlier integrated tests, not a whole-process leak-free claim.

Packaged ELF .text (previous -> current): resident 3,500,536 ->
3,500,664 bytes; model host unchanged at 805,672; Completion 283,766 ->
289,382; Messages 310,005 -> 311,477; Interactions 319,333 -> 321,669;
Responses 377,253 -> 377,653. No hardware I-cache counters were taken.

`model/benchmark_root_instructions.py` exercises the actual shape image
and libcurl loopback. With 1,110,000 authored history bytes, each pair
compares cold contiguous preparation with the same wire and changed
temporary instruction using the warmed native L and R projection.
The process is pinned to CPU 2; eight warmups and 41 measured pairs
per shape. Every wire pair matches byte-for-byte and the portable
oracle. Times are local Generate preparation only, not provider or
whole-round delay; no claim of a direct speedup against the previous
Python encoder is made.

| Shape | Contiguous median / P95 (us) | Warm median / P95 (us) | Minimum reused bytes | Maximum new sealed bytes |
| --- | ---: | ---: | ---: | ---: |
| Completion | 5,576.65 / 5,836.73 | 50.65 / 86.28 | 1,110,118 | 616 |
| Messages | 3,290.74 / 3,970.45 | 75.92 / 85.89 | 1,110,168 | 561 |
| Interactions | 3,202.67 / 4,271.64 | 58.55 / 110.55 | 1,110,187 | 607 |
| Responses | 3,197.47 / 3,765.83 | 81.49 / 97.32 | 1,110,270 | 657 |

## Native turn position and seal authority

Source commit `80ec776d` adds the exact native round number, batch
index/extent, monotonically joined tool sequence and seal resource to the
live effect contracts. Actual direct C++ tests verify two accepted tool
batches and a terminal answer, and reject a mismatched call ID without
advancing or launching another invocation. The runtime and guard tests
deliberately corrupt the Python counter view: the native position wins,
including when the provider asks for compaction. The historical
embedded demo selects its original JSON contract explicitly; its
updated C++ edge translation units and direct fixture pass syntax
compilation.

Actual TLC for the guarded TurnProgram suite passed five safe
configurations and fifteen expected mutants, including wrong ordinal,
wrong sequence, omitted index advance and omitted sequence advance.
The generated Jacquard phase and loop mode relations match. The exact
business build passed 41 CTest targets and 78 focused live/HTTP cases.
The installed CPython 3.12 wheel passed 184 tests. All local CI batches
are green after the test-only correction `e845a5a3`: the original
native core-a run exposed four interjection fixtures that did not
forward the new keyword position, then all four targeted fixtures and
both complete core-a batches were rerun from the corrected checkout.
The other six batches were unchanged. The final totals are 9,476 native
and 8,621 portable, 99 and 954 expected skips respectively, no failures.

Unsuppressed standalone resident Memcheck freed all 495 allocations;
five integrated HTTP and bridge cases reported no invalid accesses.
Integrated exit residuals were 2,544 definitely lost and 1,384 possibly
lost bytes, zero indirectly lost, from the previously observed
extension/loader stacks. No full-process leak-free claim is made.
The packaged resident ELF .text increased from 3,500,664 to
3,504,120 bytes. No I-cache or latency benefit is claimed for the
scalar authority change.

## Unified prompt surface and native L1 assembly (967839ae, 884e55db)

The typed surface capability declaration is part of the live module contract;
both local core-a batches originally rejected an unreviewed dynamic access.
After correction at 884e55db, the complete core-a batches were repeated:
3,218 native and 2,914 portable passed. The other six batches, whose source
paths were unchanged by the declaration correction, passed. Aggregating
their JUnit reports gives 9,479 native passes / 99 skips and 8,621 portable
passes / 957 skips, with zero failures/errors in either mode.

The no-exception model image passed all 41 CTest checks. Focused native
regressions passed 99 cases, contract mypy checked 102 source files, and
formal inventory matched. No new state-machine topology was introduced.
The isolated prompt layout driver passed unsuppressed Memcheck (43
allocations, 43 frees, no losses or invalid accesses). Nine integrated
resident cases passed under Memcheck without invalid accesses; residual
process loss was 2,664 definite and 1,264 possible bytes in previously
identified extension/loader paths, not a whole-process leak-free result.
The CPython 3.12 wheel from the business commit passed 137 focused cases;
the later correction was Python-only and was covered by both core-a runs.

The same-image warmed admitted L1 benchmark compared the old discarded
portable prompt draft against the new native-only surface path. Median/P95
in microseconds, Python tracemalloc peak in bytes:

| Candidates × characters | Old median/P95 | New median/P95 | Python peak old → new |
|---|---:|---:|---:|
| 8 × 256 | 339.46 / 354.42 | 254.53 / 270.17 | 27,606 → 19,193 |
| 64 × 1024 | 3,621.98 / 3,671.20 | 2,316.69 / 2,357.91 | 420,254 → 260,005 |
| 128 × 8192 | 22,658.83 / 38,354.47 | 11,815.18 / 20,119.68 | 4,525,078 → 2,365,013 |

The resident binary instruction section grew from 3,504,120 to 3,517,688
bytes; I-cache hardware counters and full process memory were not measured
by this benchmark. Proof logs: /var/tmp/pal-prompt-surface.5n8RFJ.

### Whole-resident RSS/PSS differential at 7886d28e

The private resident benchmark (updated in f2dacb28 to sample both RSS
and PSS and explicitly require the selected backend) drove a warmup and
12 ordinary turns against the same persistent loopback SSE endpoint.
The native extension was resolved from the exact no-exception build
(`MODEL_SERVICE_ENABLED=1`); the portable process used `--python-core`.
Both exited successfully and every settled L1 message and turn state
matched. The native HTTP path did not emit Python httpx request records.
An initial attempt without the extension on PYTHONPATH ran the portable
composition twice; those numbers are excluded.

| Whole-resident metric (KiB) | Python | Native |
|---|---:|---:|
| Warm idle RSS | 218,268 | 193,824 |
| Settled RSS | 220,424 | 196,524 |
| Sampled peak RSS | 220,424 | 196,524 |
| Warm idle PSS | 194,058 | 165,622 |
| Settled PSS | 196,044 | 168,146 |
| Sampled peak PSS | 196,083 | 168,346 |

Resident CPU across the measured load was 1.39 vs 0.45 seconds. This
single paired run overlapped local CI and build activity, so wall-clock
latency (median 263.67 vs 76.15 ms) is observational, not a controlled
speedup claim. The sampled process figures include native and Python
memory and shared-library mappings; sidecar processes are excluded.
PSS depends on concurrent page sharing. These are measured fixture
results, not a universal idle-memory claim. Proof:
`/var/tmp/pal-text-context-digest.Q0VnK7/runtime-native-rss-pss.json`.

## Native text context identity (7886d28e)

All eight local native/portable batches completed from the detached
business commit. JUnit totals: 9,480 native passes / 99 skips and
8,621 portable passes / 958 skips, zero failures/errors. The CPython
3.12 installed wheel passed 155 focused cases. The actual no-exception
build passed all 41 CTests; 121 focused cases, 102-file contract mypy and
formal inventory also passed. Existing turn-publication and history-round
TLC suites passed seven safe configurations and detected all 17 expected
mutants. No new machine topology was introduced.

The text hashing driver checked the old canonical JSON digest, Unicode,
control bytes, malformed input and bounded SSE2/staging-buffer seams.
Unsuppressed standalone Memcheck reported 339,369 allocations and frees,
no invalid accesses and no retained memory. Six integrated real
resident HTTP/tool cases passed under Memcheck. The unsuppressed
Memcheck process status was 17: 27 leak contexts, 2,664 definite bytes
and 1,264 possible bytes, zero indirectly lost. These match the preceding
third-party import/loader loss signature, with no reported invalid
reads/writes/frees or uninitialized use. This is not a claim of
whole-process leak freedom.

Same-image warmed context identity measurements (median/P95 in
microseconds; Python tracemalloc peak bytes):

| Candidates × characters | Authored JSON median/P95 | Native typed text median/P95 | Python peak old → new |
|---|---:|---:|---:|
| 8 × 256 | 150.78 / 177.04 | 122.05 / 139.78 | 11,879 → 1,783 |
| 64 × 1024 | 1,415.60 / 1,464.03 | 1,007.73 / 1,051.91 | 268,105 → 2,783 |
| 128 × 8192 | 9,901.96 / 10,203.49 | 5,766.73 / 6,032.65 | 3,920,765 → 3,815 |

Resident ELF .text grew from 3,517,688 to 3,520,824 bytes. The measurement
is scoped digest work, not total resident PSS; the separate whole-process
fixture above reports the latter. No hardware I-cache counter was sampled.
Proof logs: `/var/tmp/pal-text-context-digest.Q0VnK7`.

## Prepared-round lifecycle owner (9d5cd3cb)

The generated RoundResource relation matched its TLA+ phase. Actual TLC
for the augmented TurnProgram suite passed seven safe configurations and
detected all 18 expected mutants, including completion before join,
submission before start, and a cancellation that claims applied without
a joined stream. The initial zero-argument Portal constructor failed
at compile time; the explicit join policy constructor compiles and
is covered by both policy branches in the guarded model.

All 42 CTests passed on the final exception-disabled native image.
The focused production boundary, resident bridge and HTTP cases passed
103 tests, contract mypy checked 102 files, and formal inventory matched.
Full native and portable batches from the detached business commit:
9,487 native passes / 99 skips and 8,621 portable passes / 965 skips,
zero failures/errors. The CPython 3.12 wheel's first run hit exhausted
/tmp tmpfs in three fixture copies. With a new disk-backed short temp
root all 88 installed-wheel cases passed.

The isolated resource driver built with -fno-exceptions and its final
unsuppressed Memcheck result was zero heap allocations and zero errors.
Fourteen integrated native/portable resource and resident HTTP/tool
cases passed Memcheck, with zero invalid-access contexts. The run
reported 2,584 definite and 1,344 possible bytes in extension/loader
paths, zero indirectly lost; leak contexts were not counted as
access errors. This is not whole-process leak freedom.

Resident ELF .text grew from 3,520,824 to 3,540,152 bytes, including
the Portal class binding; no hardware I-cache counters were sampled.
Proof logs: `/var/tmp/pal-round-resource.JXKVHW`.

## Shape-owned generation policy (8ca63d36)

The actual loopback wire comparison exposed the old Interactions
full-replay `store: true` defect. The corrected image supplied the
explicit store policy and all 188 final focused cases passed, including
ordinary effort/manual budget, exact model sampling defaults and overrides,
always-adaptive refusal before send, and earlier-image route refusal.
The first all-target build exhausted /tmp tmpfs. Rebuilding with disk
temporary files completed; the first CTest rerun then exceeded the UNIX
socket path bound. With a short disk-backed temp root all 42 CTests
passed. Model-registry TLC was retried after Java's temporary-directory
failure; all 35 safe configurations and 113 expected mutants passed
in the corrected environment. No topology was changed in this slice.

All eight full local batches passed from the detached business commit:
9,506 native passes / 99 skips, 8,623 portable passes / 982 skips, zero
failures/errors. The installed CPython 3.12 wheel passed 238 focused
cases. Contract mypy and formal inventory passed.

Twenty-one integrated real wire/resident cases passed Memcheck
(no invalid accesses). The process reported the previously observed
2,664 definite and 1,264 possible bytes in extension/loader paths,
zero indirectly lost; loss contexts were not counted as access errors.
This is not whole-process leak freedom. Proof:
`/var/tmp/pal-shape-policy.g61DX7`.

### Private presentation poll benchmark (d3ad0dd5)

A same-image loopback stream emitted 100 heartbeat comments, one answer,
and the joined terminal. Seven alternating raw/filtered pairs produced
identical answer text. Median raw/filtered counts were 100/3 poll
tickets and 97/0 headless Activity receipts. Process CPU was
21,454.53/14,678.76 microseconds, including the local server thread and
native host; wall time is intentionally dominated by the heartbeat
schedule. The FF continuation's capture is statically checked to fit
its SBO storage. This is not a claim that every component of a lower
Portal invocation is allocation-free. Proof:
`/var/tmp/pal-filtered-presentation.r7zdqC/benchmark.log`.

## HTTP inactivity ownership (167251cc)

The typed timeout contract distinguishes an overall bound from a progress
inactivity bound. The transport pool owns the inactivity deadline and
rearms it on actual progress, not on an unrelated model policy timer.
Seventeen private loopback cases passed; the focused suite returned 76
passes and eight driver-dependent skips. All 42 CTests, formal inventory,
and the 102-file contract mypy check passed. Actual HTTP-pool TLC passed
six safe configurations and detected 13 expected mutants after correcting
the receiver-retention model.

All eight full detached local batches passed: 9,516 native passes / 99
skips, 8,624 portable passes / 991 skips. Installed-image CPython 3.12
verification passed 65 and skipped 26 standalone-driver-dependent cases.
The isolated unsuppressed pool driver freed all 4,547 allocations and
reported zero errors. Four integrated cases passed Memcheck with zero
invalid-access contexts; the process reported 2,664 definite and 1,264
possible bytes, zero indirectly lost. This is not whole-process leak
freedom. Proof: `/var/tmp/pal-http-idle.b5xZLW`.

## Filtered resident presentation (d3ad0dd5)

All 42 CTests and 93 focused cases passed (one standalone driver skip).
Actual model-registry TLC passed 35 safe configurations and detected
115 expected mutants. All eight full detached local batches returned
zero failures: 9,518 native passes / 99 skips, 8,624 portable passes /
993 skips. The installed-image and integrated Memcheck checks are tracked
separately; the same-image CPU and poll-ticket benchmark above does not
substitute for them. Proof: `/var/tmp/pal-filtered-presentation.r7zdqC`.

The installed filtered-presentation CPython 3.12 image subsequently passed
all seven selected presentation/default-resident cases. Both private
filtered-poll cancellation/heartbeat cases passed unsuppressed Memcheck
with zero access errors. On the default interpreter allocator the process
reported 240 definite bytes in three Pydantic extension allocations and
1,696 possible bytes; zero indirect loss. An alternate `PYTHONMALLOC=malloc`
run reported CPython import/type registration allocations as well and is
retained separately, not compared numerically against the default allocator.
Neither run establishes whole-process leak freedom.

## Scoped Messages and native L/R (d9de89fc)

The initial tests uncovered a scoped reminder metadata refusal. The owner
now retains the raw record and normalizes its three proven local fields
only in the distinct scope-preserving wire projection. All eleven final
scope cases passed, including exact Python wire proof under a runtime
prompt that forbids native L/R materialization, four contiguous/split
wire layouts, independent ordinary/scope cache tokens, and typed invalid
predecessor/feature refusals. The broader suite passed 240 tests; 102-file
mypy passed. Portable-focused verification returned 169 passes/seven skips.
All 42 exception-disabled CTests passed.

Actual TLC regenerated and checked history-round (two safe/two mutant),
turn-publication (five safe/15 mutant), and model-registry (35 safe/115
mutant) configurations. All eight detached full local batches passed:
9,529 native / 99 skipped, 8,624 portable / 1,004 skipped. All eleven
scoped cases passed default-allocator Memcheck: zero access errors, 240
definite bytes in three Pydantic extension allocations, 1,216 possible,
zero indirect. The alternate malloc-allocator run is retained separately;
it also had zero access errors but reported interpreter import/registration
allocations. This is not whole-process leak freedom. Installed-wheel
verification is tracked separately. Proof: `/var/tmp/pal-anthropic-scope.HnlxRv`.

The exact `d9de89fc` CPython 3.12 wheel was then built and installed in a
private image (module origins verified). All 155 installed scope, turn-table
and portable instruction-policy cases passed; no resident activation occurred.

## Automatic cache affinity (44622316)

The final committed image's 20 private loopback parity cases cover all
admitted affinity combinations, Unicode/escaped scope identity, contiguous
and frozen-L requests, profile/default/disabled snapshot changes, retained
replay marker removal, and same-named fields inside a user tool schema.
The real default-runtime OpenAI-provider two-turn case passed with stable
cache key, no Python wire encoding and the existing native L/R ownership
assertions. The initial aux regression showed that an explicit cache policy
must still permit independent Count/Describe; the corrected configuration
fence preserves that admission without admitting native generation or
explicit compact. All three targeted aux cases and the final broad suite
(171 passed/eight standalone skips) passed. The earlier combined runtime
suite passed 194 cases with 26 skips and only this now-corrected failure.

All 42 exception-disabled CTests passed, the 102-file mypy and formal
inventory checks passed, and actual model-registry TLC passed 35 safe
configurations/detected 115 expected mutants. All 20 affinity parity cases
passed default-allocator integrated Memcheck with zero access errors,
240 definite bytes in three Pydantic extension allocations, 1,216 possible,
zero indirect. This is not whole-process leak freedom. Full detached and
installed-wheel verification continue independently. Proof:
`/var/tmp/pal-auto-cache.lFRIwK`.

Human source review `daa42e3e` is a formatting-only child of `44622316`;
all 265 changed paths were independently regenerated with the human
formatter from the exact development commit and compared byte-for-byte.

The exact automatic-affinity commit subsequently passed all eight full
local batches: 9,551 native / 99 skipped and 8,624 portable / 1,026 skipped,
zero failures. The privately installed CPython 3.12 wheel passed all 49
selected affinity/scope/shape/default-resident tests (43 deselected).

## Immutable upload subranges and insertions (6330c98f)

The actual HTTP loopback driver now uploads and reuses multiple slices of
one resident-created backing allocation, with prefix/tail fragments spliced
at validated source coordinates. Nineteen loopback/TLS/upload cases passed;
20 bridge-only cases were skipped in that driver-specific invocation.
The no-exceptions pool driver checks pointer-identical backing subranges,
nested/empty ranges, source lifetime, partial reads, stale source identity,
invalid offsets, duplicate positions, and unsealed fragments. Unsuppressed
Valgrind freed all 4,556 allocations and reported zero errors or leaks.
All 42 exception-disabled CTests passed; actual HTTP-pool TLC passed six
safe configurations and detected all 13 expected mutants. No new async
state-machine topology was introduced. Proof: `/var/tmp/pal-upload-slice.0Xnm9W`.

## Native Responses marker wire compiler (focused proof)

Sixty actual loopback parity cases passed, spanning explicit lookup limits
4/52, hybrid, direct/gateway affinity, contiguous and three split layouts,
raw versus native history pins, restored/replaced compact-window spans,
continuity anchor replacement, tool-call closure and dynamic cuts. The
extra invalid-mount, mismatched-affinity and failed-storage/reuse cases
passed (six including the real wire metrics driver). The broad native
suite passed 317 tests. The proof keeps direct resident explicit-cache
admission separate; it validates the lower shape compiler, not an
unimplemented cache lifecycle.

For the real native/libcurl driver with a 1,613,469-byte initial body,
contiguous encode and cold L prepare transmitted byte-identical JSON.
Two warm marker-chase requests reused 1,612,633 bytes each and newly
sealed 904 and 974 bytes respectively. A refused replacement published
zero HTTP admissions, and the previous L still produced the correct
next warm request. In the final focused sample, cold prepare CPU was
4.556 ms and warm prepare CPU was 90/57 us (isolated driver measurements,
not end-to-end inference latency; no hardware I-cache counter sampled).
Proof: `/var/tmp/pal-response-marker.8UaODD`.

The `2046dc40` exception-disabled image passed all 42 CTests. The real
standalone marker-chase driver also passed unsuppressed Valgrind: all
15,231 allocations were freed (69,753,508 allocated bytes total), zero
remaining heap blocks and zero errors. Full detached batches, the
installed-image test, and integrated Memcheck are still separate proof
runs.

The exact marker-wire commit subsequently passed all eight full local CI
batches: 9,617 native / 99 skipped and 8,624 portable / 1,092 skipped,
zero failures. The privately installed image passed all 192 selected tests.
Integrated default-allocator Memcheck passed all 65 marker cases with zero
access errors, 240 definite bytes in three Pydantic allocations, 1,216
possible, and zero indirect. This is not whole-process leak freedom.

## Native Responses marker evidence (focused proof)

The shape now retains bounded canonical prefix-digest states and structural
coordinates with frozen L, not a second materialized provider payload.
The Generate receipt provides typed marker paths, owner identity and
position, closed-anchor facts, exact portable fingerprints and prefix/context
estimates. All 65 focused loopback/refusal tests passed, including exact
portable evidence comparisons, floating-point tool-schema values and
root request instructions. This proves evidence production; explicit/hybrid
resident admission and the keepalive lifecycle remain separate work.
Four invalid-receipt regressions additionally prove both poll and stream
cleanup, retaining the original refusal and surfacing cleanup failures.
Proof: `/var/tmp/pal-marker-evidence.2xyjWa`.
All 42 exception-disabled CTests, the contract mypy and generated formal
inventory checks passed. No new state-machine topology was introduced.

## Native marker receipt accounting (prepared admission)

The existing cache coordinator now accepts typed native marker receipts under
an explicit policy/binding fence. It shares the portable tail scope identity,
audits the exact routing controls and bounded paths without a provider JSON
materialization, retains a lazy immutable prefix cut for cold anchor readers,
and preserves the reminder estimate and provider-read authorization rules.
An unbound, mismatched, closed-turn or evicted-scope receipt cannot submit.
Overlapping receipts cannot displace the newer retained anchor, and transient
history does not replace the resident reminder. The bound endpoint plan now
keys the cold native shape configuration by marker policy, not logical scope;
local continuity coordinates survive the bridge on capable images.

All 60 real loopback marker matrix cases compared the native accounting plan,
wire audit fingerprint, eligible anchor and reminder basis to the portable
oracle. The broader native suite passed 227 cases; the portable cache suite
passed 99; all 23 focused refusal/ownership/mount cases passed (60 matrix
cases deselected). The 102-file mypy and 22 boundary regressions passed.
Proof: `/var/tmp/pal-marker-accounting.JGiD0W`.

Direct resident explicit/hybrid admission is still fenced: heartbeat replay,
compact-prefix proof and provider transformation evidence must be integrated
before opening it. Full component-drift diagnostics are not inferred from
marker coordinates or prefix token estimates.

## Native provider evidence and retained-prefix heartbeat

Responses now carries typed provider context, transformations (including
unreported versus explicitly empty), reasoning item identities and cache
diagnostic facts through the actual model observation path. Early SSE
facts survive in the polling/presentation lane instead of being discarded
as transport-only activity. The terminal decoder accepts explicit cache
write counters and reported cost, rather than manufacturing zero writes.
Shape ABI 26 / model host SO 25; the semantic IR ABI remains unchanged.
Twelve real JSON/SSE/sync/poll/presentation combinations matched the
portable response evidence and usage oracle; six malformed receipt cases
refused. The broader regression passed 157 cases, and all 42
exception-disabled CTests passed. Actual model registry TLC passed 35
safe configurations and detected 115 expected mutants, including the
Responses item, observation slot and semantic-draft relations.
No new state-machine topology was introduced.

The cold heartbeat driver now retains the exact previously admitted L
access token and marker evidence plus the immutable request source. It
cannot republish the old L: an obsolete token or changed marker receipt
refuses before provider submission. Both ordinary effective and wholly
native table-pinned L fixtures exercise the real HTTP path. The original
provider input, effort, instructions, tools and marker controls are
unchanged; only the 16-token output budget and trailing unmarked PING
are new. A provider-reported reasoning removal prevents renewal even
with complete cache-read usage. Hot compact proof requires the exact
prior last marker fingerprint at the same wire path and consumes its
claimed epoch once. The final keepalive/provider/boundary suite passed
72 cases, with the 102-file mypy clean.

Integrated provider-evidence and retained-heartbeat Memcheck passed all
18 and eight tests respectively with zero access errors. Both retained
240 definite bytes in three Pydantic allocations, 1,216 possible, and
zero indirect. Whole-process leak freedom is not claimed.
Proof: `/var/tmp/pal-provider-evidence.TLrdLo`.

The first provider-evidence slice covers terminal success and positive
created/progress receipts. Remaining work includes complete failure/outer
SSE evidence and raw alias accounting, full native wire component drift
comparison, and opening/testing the actual automatic route selection for
explicit/hybrid policy. This is not yet a claim of resident marker-route
completion.

## Complete Responses provider observations (ABI 27 / host SO 26)

The Responses decoder now retains selected outer SSE reporting fields in its
compiled event schema, while ordinary deltas still bypass an event DOM.
Provider failure, malformed semantic terminal and truncated stream receipts
carry the facts already observed; the endpoint facade no longer erases the
reported counters or identity on an intermediate semantic preview. Valid
numeric aliases are accumulated in a typed, field-prioritized Responses
usage book, retaining all raw alias observations and explicit zero/missing
semantics. Anomalies remain visible, including contradictory partitions,
instead of silently reporting a successful cache read. Nonterminal partial
usage remains partial even when the transport or provider subsequently fails.

Eight real endpoint-owner cases exercise successful alias/outer reporting,
provider refusals (including a bare failure without terminal usage), partial
and truncated SSE, evidence on an actual text delta, and anomalous counters.
The portable observer is the oracle for exact attempt metadata and raw counter
order; Python codec encoding is forbidden in those native test cases.
The final focused image passed 34 cases, including all eight retained-prefix
heartbeat cases. Before two final numeric/bare-error edge corrections, the
broader native/cache/boundary suite passed 190 cases, actual runtime and
standalone service regression passed 64, all 42 exception-disabled CTests
passed, and the 102-file mypy was clean. Actual model-registry TLC passed 35
safe configurations and detected all 115 expected mutants. Default-allocator
integrated Memcheck passed 33 cases with zero access errors, 240 definite
bytes in three Pydantic allocations, 1,216 possible, and zero indirect.
The final edge corrections were rebuilt and compared in the 34-case run.
Proof: `/var/tmp/pal-provider-complete.3TodPw`.

The remaining Responses route fence is full incremental wire component drift
comparison and final automatic explicit/hybrid admission; the evidence path
no longer needs to reparse provider response bodies in Python.

## Default Responses marker generation and immutable wire description (ABI 28 / host SO 27)

The shape seals ordered wire-unit digests beside the retained L fragments.
Its actual prepared receipt owns an immutable description through the common
IR image, independent of the lifetime of the shape SO. Component drift,
parameter drift, first differing component/item, dynamic and stable prefix
comparisons use the portable description as the independent oracle.
Identical immutable slices are skipped by identity, not scanned in Python.
A cold compatibility route alone may import/export the descriptor's hashes
and lengths; it does not export the original provider request or frozen L.
The full-body hash is explicitly unavailable on the native marker route.

Automatic direct admission now requires marker evidence, wire description,
complete provider evidence and the direct bridge. Four actual endpoint
configurations (official/gateway × explicit/hybrid) compare their outgoing
body and diagnostic facts with the portable compiler, exercise a cold route
transition in both directions, and run actual async LLMRuntime generation
without allowing Python encode or frozen-L materialization. Explicit cases
also exercise retained heartbeat and one-shot semantic compaction epoch
consumption. Provider-specific /compact remains cold for marker profiles.

The exception-disabled image passed 82 focused parity/keepalive cases,
90 runtime and auxiliary cases (8 skipped), all 42 CTests and 102-file
mypy. The 147-case portable cache/boundary suite passed before the final
local-only epoch admission correction. Actual TLC passed 35 safe models
and detected all 115 expected mutants. Integrated Memcheck passed 12
endpoint/keepalive cases and four final async runtime cases with zero
access errors or indirect losses. The latter retained 160 definite bytes
in two Pydantic allocations and 1,296 possible bytes; whole-process leak
freedom is not claimed.

The 1.61 MB marker chase reused 1,612,633 serialized bytes on each warm
request, sealing only 904/974 bytes, with 151/117 microseconds preparation
CPU versus 17.874 ms for the contiguous cold preparation in that run.
The route test also proves at least 160 immutable shared units skipped.
No new state-machine topology was introduced. Proof:
`/var/tmp/pal-wire-diagnostics.K3Apjm`.

## Native standalone Responses compact cache policy (ABI 29 / host SO 28)

Official Responses explicit/hybrid compact now selects the native owner
by default on the new capability. Count remains a raw operation schema,
including existing replay controls. Explicit compact has a separate native
projection purpose: it reclassifies the preamble and closed source, removes
configuration updates before selecting coordinates (including invalidating
a removed continuity target), cleans only known protocol-control nodes,
and overlays the selected marker fragments. The native L pins are reused;
raw Count wire and normalized compact wire are intentionally distinct.
Marker-only encoding does not calculate unused generation digests.
Hybrid compact emits no new markers or generation cache options.

A prepared compact receipt includes the actual marker count, including
reported zero and any raw replay markers on an ordinary compact. Old
images or preparation failures report unknown rather than inventing zero.
This evidence does not replace the resident generation cache scope.
Malformed new receipts close their unsubmitted stream and preserve errors.

Four actual runtime configurations compared the exact count, compact and
successor bodies with the portable runtime, including contiguous and frozen
native history, explicit/hybrid, empty-scope affinity fallback, tool
closure, effort removal and raw replay controls. All four also compacted a
previous native window, covering preservation and invalidation of preamble
spans and retaining the sealed compact replay. Python encoding, legacy
worker and frozen-L materialization were forbidden on the native path.

The focused suite passed 22 cases, including invalid mounts and malformed
receipt cleanup. The broader shape/auxiliary/cache/boundary suite passed
216 cases (8 skipped); all 42 exception-disabled CTests and 102-file mypy
passed. Old-image admission still passed five selected tests. Actual TLC
passed 35 safe configurations and detected 115 expected mutants.
Integrated Valgrind passed all 22 focused cases: zero access errors and
indirect loss, 240 definite bytes in three Pydantic allocations, 1,216
possible bytes. No new lifecycle topology was introduced.
Proof: `/var/tmp/pal-compact-markers.CW8cBO`.

The detached full local regression of `d8bb2f00` subsequently passed all
eight batches on CPython 3.13: 9,673 native / 99 skipped and 8,647 portable /
1,125 skipped, zero failures. The temporary worktree and per-batch homes
and pytest roots were automatically removed. Proof remains in
`/var/tmp/pal-wire-diagnostics.K3Apjm`.
At `66ca8b15`, the subsequent real resident HTTP and route suite passed
64 cases; proof in the compact marker directory above.

## Shared Responses marker mount and exact raw Count inspection (ABI 30 / host SO 29)

Prepare Count and Describe against a raw auxiliary projection purpose on
the same immutable endpoint mount as generation. Compact's separate
operation purpose remains unchanged. A disposable Count may reuse the
generation L's exact byte pins only if the source and projection policy
match and no replay protocol controls were removed from that frozen L.
The active prefix has its own compatibility test. A dirty active prefix
is rebuilt locally from the borrowed L; a dirty L takes the separate lazy
raw Count projection. Neither path can mutate the generation prefix or
diagnostic pins, and raw Count emits no new cache markers. Count's exact
wire digest still reads the submitted bytes; no O(1) total Count CPU
claim is made. Raw replay controls are represented in the original codec
diagnostic hash and preamble equivalence even when the transmitted
generation wire cleans them.

Three real libcurl tests alternate Generate, Count, Generate, Count,
Generate with clean L, a raw replay control in L, and a raw control in a
pinned active range. All wire bodies match the independent Python codecs.
In the clean case Count reuses 1,468,541 bytes and seals 516/584 bytes;
dirty active Count reuses the same L and seals 682/750 bytes. A dirty L
requires the first raw Count to seal 1,469,223 bytes, then reuses
1,468,707 bytes on the next Count. Generation retains its own 1.468 MB
prefix throughout, sealing only 904/974 bytes on the two warm requests.
The default endpoint route also interleaves actual Count and generation,
validates the common mount identity and proves frozen diagnostic-unit
reuse, including raw replay diagnostic parity.

Two private 12-turn completion SSE benchmark pairs, after the earlier
full local CI finished and without overlapping compilation, ran the
ABI-30 build before the final Responses-only diagnostic correction.
Both pairs matched settled history and loaded their requested runtime
profiles. Resident-only CPU was 0.70/0.71 s (Python) versus 0.35/0.34 s
(native). Settled PSS was 197,138/197,005 KiB versus 179,460/179,946
KiB; RSS was 214,876/214,724 KiB versus 197,272/197,724 KiB.
Local median socket latency was 63.62/63.03 ms versus 64.20/62.65 ms,
and p95 82.86/85.42 ms versus 68.21/67.82 ms. These short-request
samples show lower CPU and tail latency, not a large median speedup;
sidecars, external inference, and live-provider network latency are
excluded. The earlier contention-affected wall-clock ratio is not a
controlled speedup claim. Proof: `/var/tmp/pal-marker-aux-mount.AkcWyR`.

The final image passed 16 targeted route/projection cases, all three
clean/dirty/active Count inspection cases, 289 broader cases (8 skipped),
42 exception-disabled CTests, and 102-file mypy. Five old-image cases
preserved the previous separate-mount contract. Actual TLC passed 35
safe configurations and detected all 115 expected mutants; no new
state-machine topology was introduced. Integrated Memcheck passed 26
cases with zero access errors or indirect losses, 240 definite bytes in
Pydantic allocations and 1,216 possible bytes.

The same paired private SSE workload was repeated with 32 KiB of
synthetic user text on each of 12 measured turns (396,933 serialized
history bytes; exact history parity in both pairs), after CTest, TLC,
Memcheck and the broader tests had joined. CPU was 0.92/0.96 s versus
0.38/0.39 s; settled PSS 200,872/200,552 KiB versus 183,121/183,142
KiB. Median local response latency was 80.59/86.15 ms versus
66.89/68.56 ms; p95 125.20/130.59 ms versus 70.15/73.85 ms.
Only the resident process was measured; the provider was the same
fixed loopback SSE fixture, and the synthetic history was retained rather
than discarded. The large-prompt fixture source and small result logs
are in the same proof directory. Temporary private runtime roots were
automatically removed.

## Native Chat marker wire and retained merge seams (ABI 31 / host SO 30)

Completion explicit/hybrid now has a lower shape implementation of the
same bounded candidate fold as Responses, but coordinates identify
merged Chat rows and blocks. The raw string seam retains escaped content
and trailing whitespace; the final normalized text block wraps the
existing fragments. An array seam retains structural block-closing
offsets alongside each immutable chunk. Finishing the row transfers
these sites and pins to its lane manifest; checked overlays inject a
shared marker fragment without rewriting frozen content. Root guidance
can prepend a new head without renumbering cached body sites. Unicode
whitespace matches the portable merge; malformed native text cannot
disappear through a merge without a typed refusal.

The final focused suite passed 36 cases (including 20 direct/gateway ×
explicit/hybrid × head cases across every legal L or active-pinned cut,
empty/dynamic-only inputs, active seam extension, invalid policy and
affinity, and the default admission fence). A later-system seam case
also passed. The matrix compares the portable body and byte-identical
native contiguous versus split/warm bodies over actual libcurl HTTP.
The 1.83 MB seam fixture reused 1,830,239/1,830,147 bytes in explicit/
hybrid mode, sealing only 788 and 853 bytes on warm requests. Final
local preparation CPU was 48–95 us versus 5.9–6.1 ms contiguous in
that fixture. It measures the lower wire compiler only, not yet the
complete marker evidence or whole-turn latency.

All four large standalone wire/projection Memcheck cases freed every
allocation and reported zero errors. The broader suite passed 282 cases,
nine actual default/pilot resident HTTP cases passed, all 42 exception-
disabled CTests and 102-file mypy passed. Actual TLC passed all 35 safe
configurations and detected 115 expected mutants. No lifecycle topology
changed. Proof: `/var/tmp/pal-chat-marker.tELPfw`.

Default Completion explicit/hybrid admission still requires native
prefix fingerprint and raw merged-row diagnostic evidence. Lower wire
parity alone does not grant admission or imply end-to-end cache-plan
parity.

## Native Chat prefix evidence (ABI 32 / host SO 31)

The common Chat row emitter drives both the wire compiler and a separately
retained digest view. The latter maintains canonical sorted JSON SHA-256
states for closed rows and the open string/array seam, and snapshots only
bounded candidate paths. A root-guidance change invalidates the sequential
fingerprint lineage without invalidating the immutable wire pins. The typed
receipt carries `messages` or `input` as an explicit root at both header and
point level. It distinguishes the portable pre-normalization raw span
estimate from the normalized boundary estimate, including original replay
controls, unclaimed guidance, empty requests and legacy receipt decoding.

The 20 direct/gateway × explicit/hybrid × head-case matrix compares exact
wire, point paths/owners/labels, SHA-256 fingerprints, prefix estimates and
context estimates across every legal L or active cut. The 27 focused
projection cases passed, including changed-head reuse; the additional two
active-array receipt checks passed. On the 1.83 MB fixture the complete
wire + prefix evidence preparation cost 12.1–12.5 ms CPU contiguous and
95–198 us when warm, with 788–865 newly sealed bytes. Changing head guidance
cost 6.85–6.93 ms to rehash the prefix while reusing the original upload
pins; repeating that guidance returned to the warm path. These are local
preparation measurements, not model or full-turn latency measurements.

All 96 native receipt/accounting cases, 244 broader route/shape/cache cases,
15 root/receipt-contract cases, eight private runtime HTTP cases, 42 native
exception-disabled CTests and 102-file mypy passed. Actual TLC passed 35
safe models and detected 115 expected mutants. Four standalone large
projection Memcheck cases freed all heap blocks with zero errors. No new
lifecycle topology was introduced. Proof: `/var/tmp/pal-chat-prefix.DvLvGS`.

Default Completion explicit/hybrid remains gated pending raw merged-row
wire diagnostics and resident plan admission parity. No live runtime was
activated; all checks were local.

## Native Chat raw wire diagnostics (ABI 33 / host SO 32)

Chat's raw diagnostic units now originate in the native merged-row fold.
The first array row owns the envelope and its blocks; appended blocks union
that owner and the appending semantic region. The indivisible string row
keeps the original and mixed-region group SHA states across merge seams.
Raw replay controls, ordered JSON and root guidance are preserved in this
view independently of the normalized marker wire. Frozen units are sealed
as reusable immutable pins, and the prepared receipt owns the description.

The expanded matrix compares exact native and portable unit hashes,
component bytes/hashes, ordered parameter hash, marker paths/fingerprints,
and context estimates, including mixed system claims, Unicode and empty
seams, replay controls and guidance insertion. The original 27 cases and
six mixed/pin cases passed; the additional same-message dual-marker order
case passed. A 512-row retained history proved at least 1,024 shared unit
skips and fewer than 16 individually compared units on warm updates.
The 1.83 MB fixture measured 18.37–18.92 ms CPU for contiguous wire +
fingerprints + diagnostics, 101–223 us on warm requests, and 13.07 ms
when changed head guidance required rehashing while reusing upload pins.
These are preparation measurements, not whole-turn or network timings.

The 97 host receipt/accounting regressions, 250 broader cases, eight
private runtime HTTP cases, 42 exception-disabled CTests and 102-file
mypy passed. Actual TLC passed 35 safe models and detected 115 expected
mutants. Four standalone large-projection Memcheck cases freed all heap
blocks and reported zero errors. No new lifecycle topology was introduced.
Proof: `/var/tmp/pal-chat-diagnostics.Cc5ONm`.
The default Chat marker route remains fenced for complete provider response
evidence and resident admission parity. No live runtime was activated.

## Native Chat provider evidence and default marker admission (ABI 34 / host SO 33)

The Chat decoder now uses the shared inclusive-cache usage alias fold; its
selective SSE parser retains typed provider identity, usage, and the three
portable diagnostic fields. Partial reports, provider-sequence duplicates,
cache writes, costs, negative/invalid-counter anomalies, and provider
failure evidence are preserved rather than discarded or turned into a
counter-schema refusal. The final response owns the same usage snapshot.
The native marker policy binds the concrete Chat/Responses root and admits
default Chat generation only with the complete shape evidence capability.

Twelve JSON/SSE/poll/presentation provider-receipt tests matched the Python
wire observer, including partial and anomalous reports. Eight actual HTTP
cases covered direct/gateway × explicit/hybrid × JSON/SSE, retained native
history including raw replay, root guidance, marker diagnostic comparison,
usage, and the real async runtime generation program. They prohibit a
Python codec encode or frozen L materialization. The 35-case focused
route/receipt/accounting suite and all 42 exception-disabled CTests passed;
102-file mypy, formal inventory and actual TLC (35 safe models, 115 expected
mutants) passed. No lifecycle topology was changed.

All four full local pytest batches ran for both native and portable images.
One old presentation test initially rejected every activity receipt after
HTTP head; it was corrected to require that network-only activity remains
filtered while admitting the new explicit provider evidence. The complete
30-case host file and its two exact filtered-ticket cases then passed.
Additional built IR/HTTP/WebSocket/ABI drivers, initially not supplied to
the batch environment, were run explicitly; a current exception-enabled
Chat image was rebuilt and rejected by the exception-disabled host. No
production source changed between the full batches and these rechecks.
The test-ID reconciled results (raw batch XML plus explicit replacements)
are **9,773 native passed / 109 skipped / 0 failed** and **8,666 portable
passed / 1,216 skipped / 0 failed**. Skips include formal opt-ins (native
model registry separately verified), real provider E2E, the user-owned
Rust pilot without its cdylib, and optional external package/sink inputs.
The initial nonzero batch result remains in the raw proof; the reconciliation
records the exact replacement result for each affected test.

Standalone shape-driver Memcheck freed every allocation with zero errors.
Four integrated Chat route cases passed under Memcheck: no invalid memory
access was reported; the unsuppressed 240 definite bytes in three blocks
were in Pydantic import stacks, independently reproduced by importing
pydantic_core only (the same 240 bytes), with zero indirect loss. Possible
losses had third-party Pydantic/rpds import stacks. The integrated command
therefore returned 99 under strict definite-loss accounting; this is not a
claim of whole-process leak freedom. Proof: `/var/tmp/pal-chat-provider.oYBhno`
(including `ci-reconciled.json`). No live runtime was activated or pushed.

## Anthropic economic cache ledger contract

The native `anthropic_cache::Book` owns scope-incarnation/sequence-bound
pending plans and anchor/frontier credit. The resolver contract uses
owning typed span facts and bounded target/old-ID probes rather than a
linear history scan. A four-element fixed-capacity marker array enforces
priority and slot deferral without per-plan vector allocation. Planning
mutates a candidate copy, publishing only after successful proof; marker
success consumes the admitted current receipt, while superseded, duplicate,
failed or retired receipts cannot advance credit.

The differential driver compares the exact Python track-plan fields,
ordered labels/TTLs, and post-plan/post-success state across actual
Anthropic-encoded test facts. Six direct/gateway economic traces, 150
randomized rounds, four-slot ordering, incomplete frontier, unapplied
candidate credit, scope TTL/eviction ABA, resolver refusal after partial
lookup, invalid policy/receipt and numeric overflow were exercised. The
native book plus portable cache regressions passed 58 tests; all 43
exception-disabled CTests passed. Standalone Memcheck freed all heap
blocks with zero errors; formal inventory passed. The native registry
TLC suite passed 37 safe configurations (including generated
`AnthropicCachePhase` and `AnthropicCacheLedgerSafety`) and detected 120
expected mutants (five new stale-sequence, ABA, unadmitted, unapplied and
failed-write counterexamples). The generated relation was checked from
Jacquard. The model proves bounded lifecycle/authorization properties, not
numeric guard arithmetic; the latter is covered by runtime differential
and typed-refusal tests. Proof: `/var/tmp/pal-anthropic-book.MajfLT`.

This is the native owner contract, not yet a production route claim. The
next stage must bind the native Anthropic merged-row prefix and wire-site
index and actual stream settlement to it. No live runtime was activated.

## Anthropic retained economic wire and lower settlement

The actual dynamically loaded Anthropic image now consumes the native
economic book over shape-authored raw span facts, not portable fact
fixtures. The lower contract returns the exact typed ordered plan,
track fingerprints/economic fields, target coordinates, estimated
prefix/context, semantic applied IDs and lookup counts. Frozen rows
and the open merged row use immutable upload-site overlays. Raw replay
controls are replaced at the selected position or otherwise preserved.
The raw Count lane does not replace generation projection state.

Nine actual HTTP differential cases cover direct/gateway rounds,
frozen promotion, legal merge cuts, raw replay control and Unicode
root guidance, prepared-close and HTTP failure, isolated Count,
overlapping real SSE completions, large pinned L/active input, and
distinct typed artifact/turn scope identity. The receipt fields,
SHA fingerprints and ordered applied IDs are compared to the portable
encoder/planner, in addition to the uploaded JSON. On a roughly 1.8 MB
frozen/active request, four warm prepares sealed 222 new bytes each,
reused over 1.7 MB, and took 104–300 microseconds local CPU time
in the observed runs. These are local prepare measurements, not
end-to-end provider latency or a system-root-size-independent bound.

The exception-disabled full native build succeeded; 43/43 CTests
passed. Focused cross-shape/model/host/cache regressions yielded 346
passes and nine skips (including the separately exercised
incompatible-image gate); the later typed-scope differential and
actual incompatible-image test each passed. Four real-upload
Valgrind subprocesses (large pinned input, overlapping SSE, and
direct/gateway failure/count cases) freed all heap blocks with zero
errors. The complete native registry TLC suite verified 37 safe
configurations and detected all 120 expected mutants, including
the generated Anthropic phase and ledger authorization model.
Proof logs: `/var/tmp/pal-anthropic-econ-wire.87brSh`.

Default Anthropic explicit admission remains fenced: lower physical
success settlement is not the final accepted-response contract.
The production typed scope, accepted-response receipt settlement,
raw diagnostics and provider accounting/metadata must be wired before
enabling that path. No live process was restarted and no remote push
was made.

## Anthropic physically joined versus accepted receipt

The generated economic Book state machine now requires an explicit
`Join` after admitted transport success and before `Succeed`.
Physical join does not update either track. A successful lower
generation retains its exact current ticket until an acceptance close;
ordinary close, rejection, cancellation or host drain discards it.
The original bound service survives until that close, and no lower
transport buffers or decoder are retained across the acceptance window.
The typed scope also traverses actual contiguous and measured-retained
host admissions without copying the prompt.

The native economic/book suite passed 30 cases, including explicit
accept-before-join refusal, joined-but-rejected and joined-cancelled
SSE, duplicate acceptance refusal, joined-ticket supersession, scoped
credit isolation, and actual host ordinary/polled and contiguous/retained
admissions. The retained host cases forbid Python request re-encoding.
The final exception-disabled full build succeeded; 43 CTests passed.
The broader model/host/shape/cache differential suite yielded 355
passes and eight intentional non-Responses Compact skips, including
the incompatible-image rejection. Domain mypy checks passed in 102
files. Four actual lower-upload Memcheck subprocesses on the final
build freed every heap block with zero errors. The complete native
registry TLC suite verified 37 safe configurations, including the
regenerated Anthropic phase relation, and detected all 121 expected
mutants (including the new accept-before-physical-join counterexample).
Proof logs: `/var/tmp/pal-anthropic-accept.UDWgCj`.

The production invoker must still bind its accepted-attempt outcome and
native cache/diagnostic/provider receipts to this contract; default
explicit Anthropic admission remains fenced. No live restart or push.

## Anthropic native provider evidence and exclusive accounting

The actual native endpoint now folds Anthropic provider usage on the
shape side. Portable differential cases compare every usage field,
raw aliases, anomalies, cost, identity and allowlisted diagnostics, plus
the accepted semantic response's normalized identity. Cases cover
missing/empty/partial usage, explicit zero, negative/invalid aliases,
nested/outer identity, stale report sequence, terminal revisions,
JSON/SSE provider and semantic failures, truncated SSE, and ordinary,
poll and presentation consumers. The native endpoint oracle forbids
Python request encoding. The exclusive cache arithmetic rejects
unrepresentable extents; a provider rejection with an unrepresentable
counter preserves its original failure kind and submitted extent.

The full exception-disabled build and broad model/host/cache/usage
regressions passed (440 passes, eight intentional non-Responses Compact
skips). After the final ABI 37 fence and overflow-diagnostic refinement,
all 91 focused provider/economic/ABI tests and 43 CTests passed, including
same-exception-mode rejection of a previous ABI 36 image. Scalar,
batch and available SIMD parser modes compare the expanded reporting
projection. The native registry suite verified 37 safe configurations
and detected 121 expected mutants; domain mypy passed in 102 files.

Standalone final Memcheck freed every heap block with zero errors.
Seven actual integrated Python-host provider cases also passed under
Memcheck before the final ABI fence. Strict whole-process accounting
returned 99 due to the same 240 definite bytes in three Pydantic import
allocations, with zero indirect loss and no reported invalid accesses;
a separate `import pydantic_core` reproduced those 240 bytes. This is
not a whole-process leak-free claim. Proof:
`/var/tmp/pal-anthropic-provider.squlJW`.

The raw request diagnostics and accepted-attempt production bridge
remain necessary before default explicit Anthropic admission. No push
or live restart.

## Anthropic retained raw diagnostics and typed host evidence

The actual loaded shape's raw unit/component/parameter hashes and
comparison reasons now match the portable diagnostic oracle across
direct/gateway legal frozen cuts, promoted L, retained active leaves,
raw replay controls and Unicode, scoped instructions and effort rows,
empty/system-only roots, changing guidance and numeric tool schema
formatting. Non-cacheable thinking blocks can cross multiple frozen
leaves after a cacheable target; both history-to-mixed and
dynamic-to-mixed attribution branches were exercised. The 512-row
case skipped at least 1024 shared units with fewer than 16 compared
units on warm calls, and guidance changes did not reseal the upload L.
The original provider-boundary digest and economic receipt tests also
verify exact structural marker parent identity.

The actual host returns a wire-description pin and bounded typed
economic receipt on ordinary and poll, contiguous and measured
retained generation. All track fields, sequence, marker points and
applied structural paths are compared to the portable plan; malformed
receipt scopes/paths/duplicates are refused. The test exports diagnostic
units only for differential verification; production comparison uses
the immutable pin. The retained case forbids Python re-encoding.

On the approximately 1.8 MB fixture, observed warm native prepare CPU
times were 272, 319, 308 and 305 microseconds with 222 newly sealed
bytes each. The full portable encode+plan+inject+diagnostics oracle
for that same fixture measured 41.302 ms median CPU over six samples.
These are local preparation stages, not whole-runtime or network
latency, and the portable measurement is not an optimized-L/R baseline.

The full exception-disabled ABI 38 build and 43 CTests passed. The
broader model/host/shape/cache/usage/scope suite passed 459 tests with
eight intentional non-Responses Compact skips. The additional dynamic
attribution branch and final host track-field/receipt checks passed
separately. The full native model registry TLC suite checked 37 safe
configurations and detected 121 expected mutants. Domain mypy and
the new typed receipt module check passed. Five actual native upload
Memcheck subprocesses freed all blocks with zero errors. Four
integrated host receipt cases passed under Memcheck, with strict
whole-process exit 99 due to the previously independently reproduced
240 Pydantic-import definite bytes and zero indirect loss. No native
invalid access was reported. Proof:
`/var/tmp/pal-anthropic-diagnostics.Jmvsf2`.

Default explicit Anthropic admission is still fenced until production
accepted-attempt settlement, scope/keepalive lifecycle and observation
integration are wired. No push or live restart.

## Anthropic production accepted-attempt bridge (explicit selection)

The actual endpoint invoker, native host and loaded Anthropic image
now match the portable prepare/submit/accepted-success oracle across
direct/gateway, contiguous/retained and synchronous/poll variants.
Eight tests each exercise rejected successful provider results,
provider failure, an observer throwing, abandoned final output and
accepted repeats/growth. The direct count operation shares the mount,
emits raw count wire and does not change subsequent economic plans.
Wire bodies, marker decisions, token estimates, component hashes,
change reasons and applied paths agree. Tests forbid Python encode,
plan, inject, track-success fold and retained history materialization.
All host shutdowns join.

The focused prompt-cache/provider/route/keepalive regression run
passed 177 tests (before expanding the new route matrix); the final
eight-case matrix and architecture boundary suite passed 30 tests.
Domain mypy passed in 102 files. No native state machine changed.
Under unsuppressed Memcheck with the normal Python allocator, two
integrated route cases passed; strict exit 99 reports the independently
reproduced 240 Pydantic-import definite bytes, zero indirect loss,
and no invalid accesses. An additional forced PYTHONMALLOC=malloc run
also passed both route cases but reports 4,153,476 definite bytes from
the altered allocator configuration; this is not a leak-free claim.
Its excess accounting has not been independently isolated.
Proof logs: `/var/tmp/pal-accept-regression.iJlnP4`,
`/var/tmp/pal-accept-final.mERoQj`,
`/var/tmp/pal-accept-memcheck-default.jBMuCY`,
`/var/tmp/pal-accept-memcheck.VYXcez`.

The default route remains fenced for native scope/profile retirement,
authoritative settlement observations, keepalive and compact claims.
No push or live restart.

## Native Anthropic turn retirement and profile isolation

The ABI 39 exception-disabled full build passed, including the new
shared service retirement operation. The actual native host test
prepared scopes on two endpoints, retained a joined stream from a
replaced image, and changed only the cold profile generation (same
numeric economics). The new image began at sequence one with no old
submitted anchor/frontier. Turn retirement returned exactly four
scopes across the active/retired images; a duplicate returned zero.
The joined old stream's explicit acceptance was refused and normal
close succeeded. Generation requests for the closed turn, including
one addressed to a never-mounted endpoint, were refused before
transport. An unrelated scope retained its exact incarnation and
advanced sequence normally. The production runtime turn boundary
and new profile generation were also exercised in all eight
direct/gateway, contiguous/retained and synchronous/poll variants,
with Python encode/planning/credit and L materialization forbidden.

Final regression: 294 passed, eight intentional non-Responses Compact
skips; an incompatible older same-mode shape image was refused.
Domain mypy passed in 102 files, architecture checks passed, and
all 43 CTests passed. The standalone Book and registry drivers also
check multi-scope retirement, stale receipts, detached active/retired
pins, foreign-owner refusal, and exact reclaim. Both standalone
Memcheck runs freed all blocks with zero errors. Two actual integrated
retirement route cases passed under normal-allocator Memcheck;
strict exit 99 contains only the previously independently reproduced
240 definite Pydantic-import bytes, zero indirect loss, no reported
invalid accesses.

The complete native registry TLC run verified 38 safe configurations
and detected all 124 expected mutants. The new composed model checks
both generated Book instances against the closed-turn guard while an
image is replaced, and refuses dropped prepare/acceptance guards and
a premature completion that skips a captured image. The proof is
bounded to a retained closed-turn tombstone; runtime time/size limits
and the exact receipt guards are not inferred from the topology.
Proofs: `/var/tmp/pal-cache-retire.5SvgaB`.

The authoritative observation snapshot and independent native
keepalive/compact proof are still required before default activation.
No push or live restart.

## Anthropic authoritative prepare/settlement observation

The full exception-disabled ABI 40 build passed. The actual endpoint
differential matrix now compares the submitted checkpoint, prefix
coordinates, accumulated credit, candidate/delta/projection economics,
and both reporting tracks after every attempt (direct/gateway,
contiguous/retained, synchronous/poll, thresholds zero and 4096).
The higher threshold exercises positive accumulated credit, not just
marker promotion. Rejection, provider failure, observer failure,
abandonment, accepted repeated/grown requests, changed profile and
turn close all preserve the portable economic reporting behavior.
Every case forbids Python planning, encode, track-success folding
and retained history materialization. The portable tracks in the
native observer remain empty.

An actual superseded joined stream returns its original ticket with
a typed stale disposition and no ledger facts. The production endpoint
overlap test leaves one response physically joined at the yield,
accepts a newer response, and then resumes the older iterator.
The winner's observation remains exactly unchanged, and the older
attempt's diagnostic explicitly records stale settlement. Malformed
observation clock/credit/identity receipts are refused. The standalone
Book also verifies exact prepare/accept observation and stale/retired
lookup refusal.

The broad regression passed 303 tests with eight intentional
non-Responses Compact skips, including the incompatible older
same-mode image test. After the final stale-diagnostic and reporting
field refinements, the focused observation/prompt policy/architecture
checks passed 36 tests; all 43 CTests passed. Domain contract mypy
passed in 102 files and the new receipt module's standalone type
check passed. The extra ad-hoc mypy invocation over the four larger
compatibility modules is not a green gate (86 diagnostics outside
the new observation expressions after fixing the newly introduced
optional-plan narrowing).

The full native registry TLC run verified 38 safe configurations
and detected 124 expected mutants. No generated topology changed.
Standalone Book Memcheck freed all blocks, zero errors. Both final
integrated native observation/retirement cases passed under normal
allocator Memcheck; strict exit 99 contains the previously reproduced
240 definite Pydantic-import bytes, zero indirect loss and no
reported invalid accesses. Proofs:
`/var/tmp/pal-anthropic-observation.7hqMDv`.

The independent native keepalive/compact-prefix carrier and default
route verification remain outstanding. No push or live restart.

## Anthropic native heartbeat wire carrier (lower contract)

The exception-disabled ABI 41 build passed. Fourteen lower carrier
cases exercise the actual loaded Messages image and libcurl path:
direct/gateway, contiguous/frozen, JSON/SSE generation, zero-output
heartbeat response, provider refusal, explicit turn retirement,
prepared heartbeat invalidation, accepted/rejected generation,
manual thinking, forced tool selection, insufficient marker extent,
and overlapping accepted turns. Every uploaded generation and
heartbeat body matches the portable codec/injector/heartbeat oracle.
Repeated heartbeat requests reuse every submitted byte pin and seal
zero new bytes. On the large frozen-row fixture the warm generation
reuses more than 1 MB of its upload and seals under 20 KB including
the heartbeat edits. Replacing the projection for a nonresident
request leaves the accepted resident carrier exact. The heartbeat
does not reopen a retired Book. An older accepted, physically joined
generation from another turn cannot replace the newer carrier.

The full projection/model/host/cache and architecture regression
passed 423 tests and eight intentional non-Responses Compact skips,
including incompatible older same-mode image refusal. The final
expanded carrier assertions passed all 14 cases. All 43 CTests and
domain mypy (102 files) passed; the typed receipt module also passed.
Four actual native driver subprocesses (direct contiguous,
gateway retained streaming and delayed acceptance variants) ran
under strict unsuppressed Memcheck: every heap block freed and zero
errors in each process.

Complete native registry TLC verification checked 39 safe
configurations and detected all 127 expected mutants. The new
carrier model composes two generated Book relations with the
generated shape-stream relation; it detects preaccept publication,
superseded publication, and stale first-pull admission. Runtime
wire-edit and profile guards are independently tested, not claimed
by the topology. Proofs: `/var/tmp/pal-anthropic-carrier.XSdBLu`.

The lower carrier is not yet a default runtime keepalive route:
the exact host-generation binding, cold lifecycle/renewal observer
and compact-prefix proof still need to be connected and verified.
No push or live restart.

## Anthropic exact host heartbeat offers

The exception-disabled ABI 42 build and all 43 CTests passed. Twelve
actual host/shape/HTTP cases cover direct and gateway, synchronous and
poll delivery, contiguous and retained-prefix requests, exact-token
admission, repeated stale first pull, replacement and retirement,
overlapping captures and nonresident preservation. The final
receipt/dynamic-access run passed 13 tests. The broader regression
passed 353 tests with eight intentional skips; domain mypy (102 files)
and the typed evidence module passed.

Full native registry TLC checked 40 safe configurations and all 131
expected counterexamples. The new composed host model detects wrong
generation, old capture publication, retained token after replacement
and stale first pull. Its generated relations do not prove the
implementation's endpoint identity or physical I/O guards.

Two expanded integrated host cases under unsuppressed Memcheck passed
their behavioral assertions. Memcheck exited 99 for 240 definitely
lost bytes in three Pydantic import contexts (previously independently
reproduced); zero indirectly lost bytes, and no invalid access reported.
The whole Python-host process is therefore not claimed leak-free.
Proofs: `/var/tmp/pal-keepalive-host.oE4ucr`.

Native compact-prefix claim proof and the production cold keepalive
driver remain outstanding. No push or live restart.

## Native Anthropic compact claim and prefix proof

The exception-disabled ABI 43 build and all 43 CTests passed. The
shape contract tests exercise bounded digest equality with deliberately
unparseable empty manifests, changed path TTL/routing, system boundary
semantics, nested tool data, and exact heterogeneous numeric comparison
(including signed/unsigned wrap and floating-point precision edges).

The 12 integrated host/shape HTTP combinations cover direct/gateway,
synchronous/poll delivery and contiguous/left/measured projection.
They compare generation and compact bodies with the Python codec and
the portable compact-proof predicate. Changed marked content and raw
last-marker TTL refuse before HTTP; annotation-only changes to an
earlier replay block succeed through the native cold proof. Accepted
claims revoke prepared old heartbeat streams and cannot be reused.
Nonresident claims refuse without invalidating the resident carrier.

The 393-test regression initially reported 391 passes, one skip and
one dynamic-access policy failure. The newly added capability probe
was replaced with the declared module protocol attribute and explicit
older-ABI handling; the final focused architecture/host run passed
all 13 tests. Domain mypy passed all 102 selected files. An additional
strict check of the host module against its exact previous version
removed the two cache-scope wire type errors, leaving eight preexisting
unrelated errors (not a clean full-module mypy claim).

Full registry TLC passed 40 safe configurations and detected all 133
expected counterexamples. The two new mutations demonstrate wrong
claim identity and a reusable consumed claim. Physical prefix equality
is independently tested, not inferred from those generated relations.

Two integrated end-to-end claim cases passed under unsuppressed
Memcheck. The process still exits 99 for the independently reproduced
240-byte Pydantic import loss; no indirect loss or invalid access was
reported. Proofs: `/var/tmp/pal-compact-claim.gfuYTu`.

The endpoint keepalive scheduling/renewal bridge and automatic route
activation are outstanding. No push or live restart.

## Default Anthropic native endpoint keepalive lifecycle

The production endpoint now admits explicit Anthropic native
economics in automatic mode. Forty-eight actual local HTTP cases
cover direct/gateway, contiguous/retained table sources, successful
renewal and compact, changed prefix refusal, insufficient read,
provider failure, pre-admission and post-prepare cancellation, expiry,
explicit clear, credential refresh, missing usage, rejected generation
acceptance and an accepted offer superseded by clear. Portable
generation/heartbeat/compact payloads are the comparison oracle;
Python encode, marker planning and frozen history reads are forbidden
during the native run. Count and nonresident generation preserve the
accepted resident carrier. The retained compact cases run the actual
async LLMRuntime generation program, its policy snapshot and retained
measurement, the idle keepalive worker and transient compact with a
single-use native claim.

The broader 499-test regression passed 498 tests with one optional
incompatible-image test skipped. The final expanded lifecycle suite
passed all 48 cases after the transient-runtime and count assertions
were added. Domain mypy passed 102 files; the keepalive policy module
itself passed strict mypy. An additional strict endpoint/invocation
check has the same 49 preexisting diagnostics as the exact previous
revision, not a new clean full-module claim. Formal inventory passed;
the native model topology and ABI are unchanged from the preceding
40-safe/133-mutant TLC and 43-CTest verification.

Two actual integrated cases (runtime retained hot compact and
cancellation after prepare) passed under unsuppressed Memcheck.
The Python process still has the independently reproduced 240-byte
Pydantic import loss (exit 99); zero indirect loss and no invalid
memory access were reported. Proofs:
`/var/tmp/pal-anthropic-endpoint.pnDsbA`.

Four local full CI batches have been started separately; their final
results are not claimed here. No external push or live restart.

### Complete local CI after default Anthropic admission

Four Linux CI batches on the ABI 43 business revision `ec482f0f`
completed with zero failures or errors:

| Batch | Passed | Skipped |
|---|---:|---:|
| core-a | 3271 | 2 |
| core-b | 3020 | 11 |
| bunshin-a | 1852 | 33 |
| bunshin-b | 1704 | 142 |
| Total | 9847 | 188 |

The run used the actual local exception-disabled live/model build.
Skipped checks are recorded individually in the JUnit reports and
logs, including optional real-provider tests (no credentials or paid
requests), independently supplied native driver/sink fixtures, and the
untracked legacy Rust HTTP pilot (not a current core dependency). This
is local Linux evidence, not a macOS or real-provider certification.
The scratch tree was removed after all four processes joined; small
reports are retained in `/var/tmp/pal-local-ci.oJJTTN`.

## Gemini native provider evidence (ABI 44)

The previous image reproduced missing diagnostics, usage-alias refusal
and partial-settlement mismatches across 16 actual HTTP scenarios.
The new image passes 39 direct endpoint cases over JSON, SSE, descriptor
poll and filtered presentation: normal and aliased usage, partial
terminal usage, provider and malformed-event rejection, truncated
stream, empty length, nested/outer identity, duplicate and unsigned
64-bit reporting sequences. Both response and attempt receipts match
the independent portable observer; Python request encoding is forbidden
on the admitted route. The older-image admission gate and strict
receipt typing are also tested.

The final exception-disabled build passed all 43 CTests. The broader
651-test model/history/cache/architecture regression passed 650,
with one optional incompatible-image skip. The final expanded
Gemini suite passed all 39. Domain mypy passed 102 selected files;
the provider-evidence DTO module also passed strict mypy after
fixing its two preexisting typing errors. Full native registry TLC
again checked 40 safe configurations and detected all 133 expected
counterexamples. No generated transition topology changed.

Standalone Valgrind on the complete native shape-validation driver
freed all 2,279,267 allocations, with zero errors. Two integrated
Gemini cases (filtered SSE terminal and malformed-event failure)
passed under unsuppressed Memcheck: no invalid access or indirect
loss, and the same independently reproduced 240-byte Pydantic import
loss (exit 99). These are not whole Python-process leak-free claims.
Proofs: `/var/tmp/pal-gemini-evidence.8J3Ud4`.

### ABI 44 private resident acceptance and long-history comparison

The actual default native resident SSE → accepted native tool call →
decorated Facade → native result/snapshot → clean shutdown fixture
passed under unsuppressed Valgrind. It reproduced the earlier private
runtime's 2,664 definitely lost bytes in 23 dependency/loader contexts,
zero indirect loss and 1,264 possible bytes; no invalid accesses were
reported. Exit 99 is preserved. No running user resident was touched.

Two sequential private 12-turn SSE benchmark pairs used identical 32 KiB
synthetic input per measured turn and the same loopback Completion
provider. Both pairs matched all settled history (396,933 serialized
bytes), exited normally, and the native boot logs report the default
native execution/history/model/direct/persistence profile. Python
emitted 13 httpx requests per pair and the native process emitted none.
No compilation or test batch overlapped these pairs.

| Metric | Python pair 1 / 2 | Native pair 1 / 2 |
|---|---:|---:|
| Resident CPU seconds | 0.87 / 0.89 | 0.33 / 0.33 |
| Settled PSS KiB | 203498 / 203450 | 183489 / 183691 |
| Settled RSS KiB | 221096 / 221040 | 201356 / 201536 |
| Median local round ms | 69.23 / 69.57 | 65.92 / 64.26 |
| Sample p95 local round ms | 116.82 / 118.01 | 71.71 / 68.64 |

The fixture shows about 62–63% less resident CPU, about 9.7–9.8%
less settled PSS and about 39–42% lower sampled tail latency. This is
a whole-process local comparison on one machine, not a universal
speedup or claim about external model inference, network latency or
sidecars. The current records include the full identical history and
boot logs; private scratch was removed after both child processes joined.
Proofs: `/var/tmp/pal-gemini-evidence.8J3Ud4`.

## Warm compact immutable range composition (ABI 45)

Actual native history selections now preserve complete L pins and select
partial L/R boundaries without Python message reads. The dedicated tests
forbid settled and active compatibility readers during warm preparation,
verify the ordered region overlay across settled and partial active cuts,
and compare exact raw/wire metadata. Detached pins remain readable after
table replacement. Duplicate IDs, invalid extents and semantically different
raw/wire pairs are refused. A native IR driver checks that composed message
parts retain the original address, region and effective metadata selection
are part of cache identity, and splice/append preserve both overlays.

The actual native Responses model host receives the compact and repair
request behind its original independently published L. The portable codec
wire and budget estimates agree with the native route. Earlier-image
compatibility tests also pass. The broad build passed 412 regressions;
after the final shared-inventory optimization the focused suite passed
198 cases and all 43 CTests again. Domain mypy passed 102 selected files;
strict checking of three changed modules introduces no new errors over
the previous revision (29 to 26 preexisting errors). Full native registry
TLC verified 40 safe configurations and all 133 negative mutants; the
inventory check also passed. No state machine was newly introduced.

Native exception-disabled range composition under Valgrind (300 KB of
message text) freed all 1,030 allocations, with zero errors and no leaks.
Two actual integrated warm compact tests also passed under unsuppressed
Memcheck. The Python process retains the independently reproduced 240-byte
Pydantic import loss (exit 99), zero indirect loss and no invalid access.
This does not claim that the whole interpreter is leak-free.
Proofs: `/var/tmp/pal-history-ranges.qDC8ll`.

### Complete local CI and targeted range-cut measurement (ABI 45)

All four local Linux CI batches on the business revision `88005e02`
completed without failures or errors using the exception-disabled live/model
build. The optional independently supplied driver fixtures and real-provider
cases remain separately accounted for by the JUnit skip reports.

| Batch | Passed | Skipped |
|---|---:|---:|
| core-a | 3262 | 1 |
| core-b | 3078 | 12 |
| bunshin-a | 1852 | 33 |
| bunshin-b | 1704 | 143 |
| Total | 9896 | 189 |

The scratch tree was removed after all four processes joined. Reports:
`/var/tmp/pal-local-ci45.9uUfHO`.

Six fresh-process range-cut measurements ran sequentially afterward,
with no test or compile jobs overlapping. The fixture holds eight native
batches (256 messages, 8 MiB of text) and cuts inside batch seven, retaining
209 history messages and the preamble before appending one instruction.
The baseline disables the range composer to reproduce the old Python
compatibility cut; it is not a benchmark of the entire old resident.
Both routes return the identical ordered IDs. Native performs zero cold
history reads, whereas the baseline performs one full settled read.

| Metric | Python compatibility | Native ranges |
|---|---:|---:|
| Median cut time (ms) | 27.865 | 0.081 |
| Median incremental PSS (KiB) | 9696 | 120 |
| Peak RSS increase (KiB), observed range | 10840–10912 | 0–256 |

This approximately 345x reduction concerns only partial anchor selection,
not model latency or whole-resident throughput. Fixture and raw results:
`/var/tmp/pal-history-ranges.qDC8ll/bench-cut.py` and `bench-cut.log`.

## Pinned warm history shells (ABI 45 capability extension)

Actual loopback Responses generation returns a detached native terminal
parts/replay receipt. Warm admission composes it, metadata-only replacements,
parts-only and replay-only wrappers with a selected native history range.
The test forbids both compatibility body readers, checks exact raw/wire
canonical values and the live warm anchor's L coverage through the real
HistoryProjection path. A native terminal response is also published into
live L1 from its response pin. The existing native compact proposal suite
checks actual opaque output and sealed marker composition without Python
reads, and refuses a mismatched route. Invalid message identities,
nonempty part placeholders and replay bindings are refused, not replaced
with an unrelated response.

The exception-disabled native turn table contract checks that the raw and
standard metadata-filtered wire view share the actual message parts and
replay addresses. A standalone 2 MiB pinned-response fixture freed all 526
allocations under Valgrind with zero errors and no loss. Integrated loopback
response composition passed under unsuppressed Memcheck; the same 240-byte
Pydantic import loss remains (exit 99), with zero indirect loss and no
invalid memory accesses. The capability does not alter the dynamic model
image ABI or any generated state machine.

The focused history/compact/architecture/IR regression passed 250 cases
and skipped eight optional shape/driver cases; all 43 CTests passed. Domain
mypy passed 102 selected files, with no newly introduced strict errors in
the four touched Python modules. Proofs: `/var/tmp/pal-pinned-ranges.U8ylmk`.
The final adjacent runtime/provider/keepalive/tool regression passed all
220 cases. No running user resident was restarted and nothing was pushed.

## Native ordinary message slots (ABI 46)

Actual loopback native Responses terminal parts/replay values are reused
in ordinary model generation, typed and legacy budget surfaces, and retained
generation. The test prohibits their Python body readers and verifies exact
portable request wire for plain inline messages, an independently owned
active right pin with an inline response, and a compatibility settled L
containing an independently pinned response. That L token is reused by an
exact live alias of the response; forged slot positions and identities refuse
before submission. Warm range admission and the actual live L1 coverage
path continue to match. The compact proposal suite exercises the existing
compact-only slots, ordered slot validation and native marker contracts.

The first adjacent provider/compact regression passed 403 cases with eight
optional skips. After the final effective-L slot connection, the focused
model-host/auxiliary/history/architecture regression passed 325 cases with
eight skips. All 43 CTests passed; domain mypy passed 102 files and focused
strict comparison introduced zero errors. The no-exceptions native driver
exercises raw/wire address sharing, a 2 MiB detached response through the
common slot decoder, and duplicate/wrong slot refusals. Unsuppressed
Memcheck freed all 623 allocations with zero errors or loss. The actual
loopback pinned model/warm case passed integrated Memcheck with the same
independently reproduced 240-byte Pydantic import loss (exit 99), zero
indirect loss and no invalid memory accesses.

Proofs: `/var/tmp/pal-model-pinned-slots.gKemlO`.

The full native registry TLC rerun on ABI 46 verified 40 safe configurations
and detected all 133 expected counterexamples. No transition topology was
changed by the slot contract. The actual default private native resident
SSE → accepted tool → decorated Facade → native history publication →
shutdown fixture also passed under unsuppressed Memcheck. Its 2,664 definite
bytes in 23 dependency/loader contexts and 1,264 possible bytes match the
prior private-runtime baseline; zero indirect loss and no invalid accesses
were reported. Exit 99 remains visible, not suppressed. No running user
resident was touched.

### Complete ABI 46 local regression and slot measurement

All four local Linux CI batches passed on business revision `4bfadfca`:

| Batch | Passed | Skipped |
|---|---:|---:|
| core-a | 3265 | 1 |
| core-b | 3078 | 12 |
| bunshin-a | 1852 | 33 |
| bunshin-b | 1704 | 143 |
| Total | 9899 | 189 |

Reports retain the individual optional driver and real-provider skips.
The scratch tree was removed after all four processes joined. Reports:
`/var/tmp/pal-local-ci46.oTm14u`.

After CI, six fresh-process sequential loopback followup generations
reused a native response with 1 MiB text. The comparison disabled only
the new pinned-message capability for the Python-materializing baseline;
both paths used the same native model host and exact provider shape.
All six actual provider requests had identical byte lengths (1,048,935)
and SHA-256. Native slots left both original response parts and replay
cold; the baseline materialized both. Median results:

| Metric | Inline Python materialization | Native slots |
|---|---:|---:|
| Whole local generation elapsed (ms) | 1020.786 | 1007.670 |
| Process CPU (ms) | 20.784 | 7.592 |
| Incremental settled PSS (KiB) | 6336 | 4156 |
| Incremental peak RSS (KiB) | 11492 | 3304 |

The local transport fixture dominates elapsed time. The CPU and memory
reduction is substantial for this exact large-response followup; it is
not an inference-performance claim or a whole-resident benchmark.
Raw fixture and results: `/var/tmp/pal-model-pinned-slots.gKemlO/benchmark-slot.py`
and `benchmark-slot.log`.

## Detached diagnostic physical R

The no-exceptions driver proves exact intra-record cut selection, immutable
base sharing, copied mutable draft, detached reads after table mutation and
clear, empty selection and invalid pin/position refusal. Unsuppressed
Memcheck freed all 1,436 allocations with zero errors or loss. The Python
regression compares the exact captured message payload against the portable
snapshot, including a live draft, and verifies that failure after advancing
the cut preserves original physical R. A failing diagnostic reader retains
the original decode failure and frame evidence. Cache anchors release
request-local diagnostic owners.

All four actual private default native two-round tool cases forbid the
diagnostic body reader on the success path and also forbid the eager
physical history read during snapshot capture; both rounds return native
pins. The focused adjacent regression passed 201 cases (23 parametrized
HTTP cases deselected); all 43 native CTests passed. Domain mypy passed
102 files. No formal relation was modified. Proofs:
`/var/tmp/pal-diagnostic-right.YoovzF`.

A local process-CPU microbenchmark of the exact diagnostic capture operation
compares the previous eager Python message payload construction with the
new pin on the same native history owner, 40 alternating observations per
path. The detached cold read was checked equal before measuring.

| Immutable payload bytes in physical R | Eager CPU median (μs) | Pin CPU median (μs) |
|---|---:|---:|
| 1,048,576 | 2,569.126 | 17.136 |
| 8,388,608 | 20,942.831 | 21.956 |

These are snapshot-only costs, not total generation latency or a
measurement of the failure-time serialization. Raw script and output:
`benchmark-diagnostic.py` and `benchmark-diagnostic.log` in the proof root.

All four full local CI batches passed on the diagnostic R business revision
`84e652ef`: core-a 3,266 passed/1 skipped, core-b 3,080/12, bunshin-a
1,852/33, bunshin-b 1,704/143 (9,902 passed, 189 skipped, zero failures).
Proof: `/var/tmp/pal-local-diag-ci.s0XgXz`; joined scratch was removed.
Both private native SSE → decorated Facade → result → shutdown cases also
passed under unsuppressed Memcheck. The same independently established
dependency/loader baseline of 2,664 definite bytes in 23 contexts and
1,264 possible bytes in four contexts remains; zero indirect loss and no
invalid memory accesses. Exit 99 is retained in the evidence. No user
resident was restarted.

## Native failed-generation response frame tail (ABI 47)

The complete exception-disabled model host and all four shape images built
with the new terminal receipt contract. The linked extension requires model
host soname 46, with the existing shared IR soname 19. The isolated
no-exceptions driver verifies moved message-buffer identity, byte-capacity
and frame-count eviction, oversized truncation, and bounded handling of a
tiny logical payload in an oversized lower buffer. Unsuppressed Memcheck
freed all 1,049 allocations, with zero errors and zero loss.

Real local HTTP JSON and SSE for Completion, Responses, Anthropic and
Gemini all exercise malformed response evidence. In each failure, the
submission observer clears the live native history before the diagnostic
reader runs; the private error record still contains the exact detached
pre-submission R. The Responses/Anthropic endpoint fixtures compare valid
failure frames against the actual portable diagnostic collector, while
success cases forbid the native diagnostic reader entirely. The
presentation and ordinary poll paths deliver only failed terminal frame
evidence. Native frame receipt refusal, invalid UTF-8, duplicate JSON
fields, non-finite constants, clipped payload and unavailable evidence
all mark the record incomplete and do not replace the original error.

The adjacent runtime/provider/architecture regression passed 177 cases.
The strengthened endpoint parity and successful-terminal reader prohibition
passed an additional 23 cases. All 43 CTests passed; domain mypy passed 102
files and the focused strict comparison had 57 existing errors and zero
new ones. The full native registry TLC run checked all 40 safe
configurations and all 133 expected mutant counterexamples, with no
transition relation changes.

The integrated native Responses SSE failure and detached R case passed
under unsuppressed Memcheck. Its 240 definite bytes in three Pydantic dependency
loss records match the known independently reproduced import baseline,
with zero indirect loss and no invalid memory accesses. The process
also reported 1,776 possible bytes (17 blocks); exit 99 remains visible.
Proofs: `/var/tmp/pal-frame-tail.7NSyPP`. No live resident was restarted.

All four full local CI batches passed on ABI 47 business revision
`bf503a0f`: core-a 3,266 passed/1 skipped, core-b 3,089/12, bunshin-a
1,852/33, bunshin-b 1,704/143 (9,911 passed, 189 skipped, zero failures).
Proof: `/var/tmp/pal-local-ci47.ArVLYA`; joined scratch was removed.

## Immutable native catalog presentation and alias projection

The final native catalog uses one typed domain representation on its
presentation-enabled manifest; contradictory JSON, wrong membership,
wrong counts, and colliding domain aliases refuse. The existing portable
directory mapping, prompt suffix (including UTF-8 character rather than
byte clipping), domain search and text projection compare exactly. Old
generation views remain immutable after attachment/withdrawal. The final
Portal tests compare 2,000 seeded mixed Unicode/ASCII/NUL/surrogate texts
against the exact portable sequential regex oracle, including overlapping
legacy spelling, ambiguous identities and replacement-produced prefixes.
A separate implementation-level scratch differential compared 10,000
texts before the no-replacement receipt refinement. Successful
non-modifying projections retain the original Python string identity.

The actual default private resident prompt fixture forbids both the
portable alias-index rebuild and the native directory JSON/materialization
path during prompt assembly. The complete adjacent execution, Bunshin,
prompt, architecture and actual runtime regression passed 267 cases.
All 43 native CTests passed; domain mypy passed 102 files and the focused
strict comparison retained the same 47 existing diagnostics with zero
new ones. Execution registry TLC verified its three safe configurations
and detected all four expected mutants. No generated relation or
model-image ABI was changed.

The final exception-disabled catalog driver passed unsuppressed Valgrind:
126 allocations and frees, zero loss, zero errors. The private default
native SSE → decorated Facade → native result → shutdown case also passed
under Memcheck, with the independently reproduced 2,664 definite bytes
in 23 dependency/loader contexts, 1,264 possible bytes, zero indirect
loss and no invalid accesses. Exit 99 remains visible.

A synthetic immutable 512-tool/32-domain generation measured the actual
Portal facade against the prior Python rebuild and legacy native-domain
JSON read. Equal output was checked before each benchmark; nine
alternating process-CPU samples were recorded without overlapping local
regression/build processes.

| Operation | Prior CPU median (μs) | Native CPU median (μs) |
|---|---:|---:|
| 4 KiB plain alias projection | 268.266 | 2.377 |
| 4 KiB mixed alias projection | 462.868 | 6.826 |
| Domain prompt suffix access | 68.813 | 0.025 |
| Normalized domain alias lookup | 59.407 | 1.126 |

The tiny prompt-suffix access measures the cached immutable generation
value, not a whole prompt compile. These are microbenchmarks, not model
inference or whole-resident timing. Proofs:
`/var/tmp/pal-native-presentation.O6DpN6`.

All four local CI batches passed on catalog presentation revision
`08fa1af5`: core-a 3,266 passed/1 skipped, core-b 3,091/12, bunshin-a
1,852/33, bunshin-b 1,704/143 (9,913 passed, 189 skipped, zero failures).
Proof: `/var/tmp/pal-local-ci-presentation.W58XKJ`.

## Lookup-only compatibility projection rebase

The audit reproduced a previously unhosted rebase creating a placeholder
projection and reading raw L, then recording a spurious rebase error.
The regression now prohibits all L/R reads on the no-lineage direct-native
history case and confirms no session or diagnostic is manufactured. A
separately hosted compatibility session still receives the correct model
seed and its established identity, without a redundant raw L read or
empty frozen-R scan. Read-only lookup works when endpoint resolution is
unavailable and cannot silently create a new session.

The adjacent history, compaction, replay, projection and architecture
regression passed 208 cases; the full native build and 102-file contract
mypy passed. Focused strict comparison retained the same 219 existing
diagnostics and introduced none. Proof:
`/var/tmp/pal-projection-rebase-audit.Q8MVmH`.

The actual isolated differential app previously failed to link its
existing stagnation digest in the standalone app-only configuration.
The explicit Crypto link repairs the build. The patched private source
tree's current observable corpus matched portable on all 13 scenario/wire
pairs. Strict internal traces remain independently reported rather than
normalized into a false internal equality claim. Proof: `/var/tmp/pal-final-observable.XXGDII`.

### Complete native generated-machine audit

All 19 native verification scripts were rerun on the current C++ business
source, plus an independently regenerated and checked ResidentPhase.
The final report set covers all 46 names declared by native
`BEGIN_MACHINE` definitions, verifies 109 safe configurations and detects
all 271 expected mutant counterexamples. One initial resident-journal
mutant hit a TLC standard-library temporary-file parsing race during
concurrent runs; the complete journal verifier rerun on its isolated
temporary directory passed, including the intended ExactJoin mutant.
The first failure log remains available and is not counted as a pass.
The report-to-machine inventory is in
`/var/tmp/pal-native-final-formal.grG8Kh/final-summary.json`.
This verifies the declared bounded state relations and safety models,
not arbitrary C++ business guards. The final lookup-only Python change
and app link edit do not change those native relations.

## Final installed acceptance (ABI 47)

The final business revision is
`c4bf4a8d0cf71581fcd0de301f9717fceb07f144`. The earlier acceptance
tables in this document are historical, not the final regression counts.
All four full local batches joined successfully on this exact revision:

| Batch | Passed | Skipped |
|---|---:|---:|
| core-a | 3,267 | 1 |
| core-b | 3,092 | 12 |
| bunshin-a | 1,852 | 33 |
| bunshin-b | 1,704 | 143 |
| Total | **9,915** | **189** |

Zero failures; the 189 skips remain visible. The actual native Release
build passed all 43 CTests. The generated-machine audit above is the final
formal evidence (46 relations, 109 safe configurations, 271 required
mutant counterexamples). The isolated observable differential matched all
13 scenario/wire pairs within its stated projection. It is not a claim
that internal traces, transport timing, or untested workloads are equal.

The final Linux x86-64 CPython 3.13 wheel was built from an archived
source tree whose 2,751 Git blob hashes were verified against that
business revision. The wheel is 7.4 MiB, SHA-256
`ab3881fabfe80a326d46e130d26b350e9bc1b8ccea6888df54d47ba76a75d337`.
An installation outside the source tree passed 79 selected real-HTTP,
execution-catalog, diagnostic, projection and round-boundary tests without
a build-tree extension override. Both private restart sequences also
passed: Python → native → Python (legacy journal); native → Python →
native (mapped journal); three settled turns each.

Unsuppressed installed-wheel Memcheck of the real SSE/decorated-tool
round passed the behavioral assertion and reported the same baseline
2,664 definite bytes in 23 dependency/loader contexts, 1,264 possible
bytes, zero indirect loss and no invalid memory accesses under the default
CPython allocator. Exit 99 is retained. A separate forced
`PYTHONMALLOC=malloc` diagnostic also passed the assertion with no invalid
access, but reported 4,626,884 definite, 64 indirect and 2,428,165 possible
bytes across the process. Among its definite/indirect records, 163 with
native-extension frames are initialization/registration stacks and one
is a 60-byte CPython dictionary-key allocation through the notice
conversion boundary. A native-module import-only run under that allocator
already reported 165,197 definite bytes. These results are explicitly
not a clean whole-process leak verdict; the raw logs and allocator modes
remain separate. Native standalone driver checks are recorded above.

### Whole-resident comparison

Two sequential paired runs on the same workstation used the *installed*
wheel in both modes, fresh private roots, a real persistent loopback SSE
server and 12 measured messages after warm-up. Each pair compared the
entire settled L1 message content and state, and both pairs matched.
The native logs show the default native composition; the Python logs
show actual httpx requests and the native logs do not. No local build,
formal verification or regression jobs overlapped the benchmark. The
existing user's live services were not stopped.

| Metric | Python run 1 | Native run 1 | Python run 2 | Native run 2 |
|---|---:|---:|---:|---:|
| Resident CPU time (s) | 0.89 | 0.31 | 0.89 | 0.31 |
| Settled PSS (KiB) | 198,047 | 179,477 | 203,946 | 179,855 |
| Median response (ms) | 68.42 | 63.77 | 71.62 | 64.56 |
| p95 response (ms) | 120.64 | 68.38 | 113.49 | 68.44 |

Across the two pairs, the mean resident CPU consumption falls 65.2%,
settled PSS 10.6%, median latency 8.4%, and p95 latency 41.6%.
This small, local workload measures the entire resident process (not its
sidecars, remote inference, or an isolated kernel microbenchmark).
It is not a universal latency estimate. ARM/AArch64 deployment and
instruction-cache measurements have not been certified by this x86-64 run.

### Ownership and activation boundary

The declared native profiles select the FF/libuv resident, typed history
and frozen-wire authority, execution/result/catalog/snapshot authorities,
four independent native shape images, generic native transport, and the
native incremental encrypted journal where its storage profile admits it.
Python authoring, decorated tool Facades, external extension effects,
bootstrap/channel adapters, and explicit portable rollback remain.
Unported custom provider hooks or wire policies still select compatibility
before operation admission (including the DeepSeek normalizer); there is
no claim that arbitrary extensions are native. The resident no longer
requires an independent Python foreground scheduler and the tested direct
profiles do not materialize native L/R to re-encode requests. Sidecar
implementations and RPC contracts remain unchanged. No live activation,
restart, push, or configuration migration was performed.

Evidence directories:
`/var/tmp/pal-final-local-ci.XhjoUK`,
`/var/tmp/pal-final-native-wheel.kDdsiD`,
`/var/tmp/pal-native-final-formal.grG8Kh`,
`/var/tmp/pal-final-observable.XXGDII`, and
`/var/tmp/pal-projection-rebase-audit.Q8MVmH`.
The final wheel is retained in the wheel proof directory's
`wheels-final/`.

### FF owner synchronization follow-up

Development revision `9f72105ce4314b66e0e89ac6b4e6232c67ea999b`
completes the direct mutex/CV removal in the Pal-owned production native
business sources (kernel, transport, live, execution, history, model,
persistence, prompt, IR and shared native headers). HTTP/WS ingress,
foreground and physical-join settlement, user admission, timer admission,
and the live notice mailbox now use owner-local state and FF transfer or
one-shot credits. The mailbox uses a bounded startup-allocated SPSC queue
and distinguishes transport admission from the actual business receipt.
A source regression rejects direct standard mutex/CV and lock-guard types
in these roots. This is not a proof of universal lock-free progress:
third-party synchronization, Python/sidecar compatibility, synchronous
external adapters, startup/join waits and harness/reference code are
outside that claim.

Local exception-disabled build and all 43 CTests passed; the final focused
suite passed 83 tests, including a 64-burst, eight-attempt mailbox receipt
test and timer facade dispatch from a worker. Four ordinary local CI
batches passed 9,966 tests with 142 skips and no failures. A supplemental
typed-IR run activated 32 of those skips and passed all 32. Remaining
skips include opt-in TLC suites outside the changed relations, external
provider/credential and pilot prerequisites, and profile-specific cases.
Mypy passed 102 contract files and formal inventory passed. The actual
generated-relation/TLC checks for the affected turn and timer programs
passed 9 safe configurations and detected all 24 expected mutants.

Standalone native user and timer lifecycle Memcheck runs at the respective
ownership commits reported zero errors and all heap blocks freed.
At the final revision, the live mailbox burst test and real private
resident SSE/tool round passed with no invalid memory access or indirect
loss. Unsuppressed whole-process Memcheck retained exit 99: the mailbox
test reported 240 definite bytes (three Pydantic import contexts,
independently reproduced by importing `pydantic_core` alone), and 1,696
possible bytes; the real round reported 2,544 definite bytes (22
dependency/loader contexts), and 1,384 possible bytes. No definite-loss
stack was attributed to the Pal native mailbox. This is not a clean
whole-process leak verdict. No new end-to-end performance measurement,
live activation, service restart or push was performed.

Evidence: `/var/tmp/pal-user-async-admission.oy9ypb`,
`/var/tmp/pal-timer-async-admission.wQWm8D`,
`/var/tmp/pal-live-spsc-mailbox.VIeBK1`, and
`/var/tmp/pal-final-lockfree-ci.ZOCjkF`.

### Independent cold L1 restoration cost (0a8f483b)

Added `history/benchmark_cold_restore.py` to measure the actual detached
MemoryRuntimeStatePort prepare/install operation using separate source
trees and processes, without bootstrap, network, real checkpoints, or
tool execution. It verifies provenance, the selected native contracts,
identical input digests and identical persisted common output (only the
three intentionally retired empty L2 fields are excluded). The explicit
full export used to establish parity runs **after** all timed and settled
memory measurements, so a diagnostic export cannot inflate them.

Three sequential alternating pairs used legacy `27874658`, development
`0a8f483b`, and the isolated passive-owner build
`build/native-cutover-channel-record` (extension SHA-256
`f08d48c17e308926d83e4762b5d7f9e30b9592caad89fa5b02188ede3c380e13`).
96 turns, 1,536 text messages, 8,192 text bytes per message, with an
explicit saved L/R cut and nonempty background handoff ledger.
Every input and common output matched all 12,864,401 bytes
(SHA-256 `102b3dcc058bdd3e1d6d0706d38d1f63181145b4ad4cb1958514758b99f8a0b6`).
Native did not create any compatibility record views.

| Median | Legacy | Native |
| --- | ---: | ---: |
| Prepare/install wall ms | 14.66 | 64.35 |
| CPU ms | 14.66 | 64.35 |
| Baseline RSS KiB | 54472 | 67924 |
| Settled RSS KiB | 67892 | 123176 |
| Baseline PSS KiB | 37418 | 46399 |
| Settled PSS KiB | 50838 | 101455 |
| Settled minus baseline PSS KiB | 13420 | 55056 |

The native cold import at this still-Python edge is **not** a performance
win: its measured latency is about 4.4x and its additional retained
process PSS about 4.1x. Those figures include allocator retention and
are not live-allocation counts. This workload starts with a Python
decoded value, so the legacy implementation can share immutable input
strings; the native path must own its separately converted values.
Do not extrapolate this to warm generation or attribute all retained
bytes to one data structure without a separate allocation/ownership
profile. The earlier ABI 44 whole-process result and this cold-only
regression are compatible observations on different workloads.

TODO after the complete ownership boundary is in place: measure the
native journal-to-history cold path without intermediate Python
materialization, profile the raw/semantic records and temporary buffers,
and rerun this fixture plus paired warm/runtime benchmarks. Keep exact
saved-cut, draft, and metadata semantics; do not remove validation or
trade away correctness to improve this measurement. This evidence does
not close the complete native startup or Memory Owner gate.

### Packed cold history value contract (614e0059)

The normal detached history import now requires
`HISTORY_COLD_RECORD_ENABLED=3`. The Portal converter receives one
owning MessagePack value (record inventory and optional saved cut).
The persistence SAX reader has a shared implementation with the
existing sorted checkpoint decoder and an ordered IR instantiation.
The text and packed adapters share the cold record/default/repair
converter and the exact candidate/cut validator; the packed reader
uses the durable journal's byte, depth and node bounds. No per-record
JSON serialization is required on the ordinary facade. Explicit
frozen in-memory containers are converted only when the packer needs
their value representation. This does not change protected output
reference ownership, parked continuation admission, or publication
topology. The remaining Python module DTO and its packing step are
explicit debt; this is not direct journal-to-table ownership.

Validation, from actual rebuilt passive-owner overlay:
- 319 focused Python tests passed, including old/foreign image refusal,
  exact text/packed ordered values and cut, malformed/binary/duplicate/
  nonfinite input, retry after refusal, foreign-owner rejection,
  frozen containers, and journal/history/metadata/manifest contracts.
- 38 of these are independent legacy differential tests against
  `27874658`, with both native exception-disabled driver input formats.
  `native_resident_manifest_test` passed.
- Actual TurnPublication suite: 5 safety configurations passed and all
  15 expected mutants detected. Generated topology unchanged.
- Projected overlay domain mypy: 120 selected files passed. Broader
  architecture checks exposed the existing file-subsystem import cycle.
  The separate external Memory port fixture had not declared the
  already-required handoff property; `49e13ce8` corrects that fixture
  without weakening property admission (10 port-contract tests passed).
  The file-subsystem cycle remains an open gate.
- Unsuppressed standalone Memcheck: valid packed record, 0 invalid
  accesses, 0 definite/indirect/possible bytes lost, 200 bytes still
  reachable in Lease registry; malformed packed input freed all heap
  blocks, 0 errors. Not a whole-process leak claim.

Repeated the previous 96-turn/1,536-message cold-only comparison
after the final build. Source `49e13ce8`, isolated passive-owner overlay
artifact SHA-256
`9b056f6c8a904a53239c70bbd38668aaec96f384b3f70bb90ac8a84842094d77`.
Three sequential alternating pairs with independent `27874658`
legacy matched identical 12,864,401-byte input/output facts, same
digest as the preceding experiment.

| Median | Legacy | Native packed |
| --- | ---: | ---: |
| Prepare/install wall ms | 14.91 | 53.83 |
| CPU ms | 14.92 | 53.83 |
| Baseline RSS KiB | 54432 | 67984 |
| Settled RSS KiB | 67816 | 111836 |
| Baseline PSS KiB | 37873 | 47394 |
| Settled PSS KiB | 51272 | 91406 |
| Settled minus baseline PSS KiB | 13399 | 44012 |

Relative to the earlier native text-contract result, measured wall time
decreased about 16% and additional PSS about 20%. The cold path is
still slower and heavier than legacy, so the earlier TODO (remove the
intermediate DTO from the actual ownership graph, then measure retained
allocation and whole-resident effects) remains. No live runtime or
deployment was touched, and the phase-4/overall cutover gate is not
closed.

### Native admitted history detachment at startup (40e4680a)

`RESIDENT_MANIFEST_ENABLED=4` and `HISTORY_COLD_RECORD_ENABLED=4`
join the actual mapped-journal recovery path to the native History
candidate without decoding L1 into the Python module DTO. The manifest
first checks the original authenticated sequence/digest and exact
or compatible module inventory, then detaches the original record
inventory as bounded bytes. The native reference inspector validates
original messages and returns only explicit retention references, before
draft normalization. The small legacy reference DTO converter preserves
first-insertion/last-value ordering and legacy conversions; it also
preserves the explicit historical replay identity check. The actual
result-store reference validation and protection method is unchanged.
The native history table consumes the same record bytes with the small
saved-root value. All modules still prepare before install; no new
state-machine topology, continuation admission, tool authorization or disk
schema is introduced.

Evidence from the rebuilt passive-owner overlay:
- 390 focused Python tests passed, including 38 independent legacy
  converter tests (both driver formats), original reference inventory
  equality with the legacy-exact reference reader, and a standalone
  reference inspector check.
- The private startup fixture uses a real encrypted mapped journal and
  native Memory/History candidates, with old and current memory schema.
  It forbids whole native envelope reads, Python L1 construction/packing,
  and the old Python reference scanner. It verifies the protection-before-
  prepare order, restores an interrupted record, and durably rebases.
  The fixture still has a Python outer runtime, not a full independent
  resident acceptance.
- The independent native manifest driver verifies an upgraded detached
  shell, exact record bytes and refusal of a missing history inventory.
  CTest passed. Unsuppressed Memcheck freed all manifest-driver heap
  blocks (0 errors); the standalone original-reference inspector had
  0 definite/indirect/possible loss and 0 errors, with 200 reachable
  Lease registry bytes.
- Actual snapshot transaction TLC: 2 safe configurations, 2 expected
  counterexamples detected. Projected overlay mypy: 120 files passed.
  Existing unrelated file-subsystem import/type debt remains open.

Added a separate `--wire` workload to the cold benchmark. Unlike the
previous DTO-only timings, it starts with an identical already encoded
synthetic MessagePack snapshot in each process and measures envelope
conversion, original reference inspection and prepare/install. It does
not measure disk authentication/I/O or actual result-store operations.
Three sequential pairs at 96 turns, 1,536 messages and 8,192 text bytes per
message matched identical input wire and all 12,864,401 common output
bytes. Legacy source `27874658`, native source `40e4680a`, isolated
passive-owner extension SHA-256
`eb081da4dcb11102822769c5131091f34d3a7d811cd2e13c4763d390a188d676`.

| Median | Legacy wire | Native detached wire |
| --- | ---: | ---: |
| Wall ms | 24.07 | 114.51 |
| CPU ms | 24.07 | 114.44 |
| Baseline RSS KiB | 55164 | 69180 |
| Settled RSS KiB | 70240 | 131544 |
| Baseline PSS KiB | 38630 | 48916 |
| Settled PSS KiB | 53652 | 111231 |
| Settled minus baseline PSS KiB | 15022 | 62315 |

This structural change does not establish a cold performance improvement.
The manifest encodes separate values and the native reference inspector
and table still each decode the detached inventory. Sharing a native
prepared value through this boundary, and distinguishing live ownership
from allocator retention, remains integration/performance debt.
The wire workload cannot be compared directly to the prior DTO-only
wall/CPU sample. No production activation, full-resident cutover or
whole-resident memory/performance claim is made.

### Committed model catalogue inspection (1434124f, model host ABI 124)

The passive model catalogue view is now a native model-owner-lane
contract, `MODEL_CATALOGUE_VIEW_ENABLED=1`. It returns the committed
generation, selected and effective identities, and exact ordered
endpoint/model/shape identities. Pending catalogue/selection publication
and stale generation refuse explicitly. The Python inspection adapter
joins the existing endpoint presentation DTOs to those identities; it
no longer independently resolves the active model or orders the native
catalogue. A missing/mismatched presentation identity is an error,
not an empty inventory. The older portable composition retains its
independent resolver. No refresh, settings mutation, endpoint activation,
provider I/O or tool permission is performed by the view. No state
transition topology changed.

Actual passive-owner overlay evidence:
- Rebuilt extension links `libpal_native_model_host.so.124`, rather than
  the preceding ABI. Extension SHA-256
  `4419dba96834f32588d8a1775e62219855b75cf82c77bfa73e24bfc726574e3a`;
  host image SHA-256
  `11766ef2005273df076928ed576f936a7af7a4588e190edb64c2137828ebb62e`.
- 98 model selection, settings, inspection, usage and existing contract
  regression tests passed. One unrelated preexisting navigation-doc
  assertion failed: `src/pal/execution/README.md:45` contains the retired
  `file_edit` spelling, present in the unchanged HEAD file. This broader
  gate is therefore not claimed green.
- Independent legacy process at `27874658` matches the emitted endpoint
  metadata, selection and labels in all three initial-selection cases
  (current, missing, and none), using identical synthetic endpoint data.
  Native tests poison Python resolver methods and its local scalar
  selection, verify a single committed catalogue read, unchanged
  SQLite state, and refusal when a presentation identity is absent.
- 320 strict-native and independent four-shape protocol/SDK cases passed
  using the rebuilt host boundary. No remote provider credentials or
  external endpoint calls were used by the passive catalogue tests.
- New standalone exception-disabled catalogue driver passed CTest,
  exercising committed versus pending values, stale reads, invalid
  candidate, retired selection and empty selection. Unsuppressed
  Memcheck freed all 19 allocations, zero errors.
- Projected overlay domain mypy: 120 source files passed. No existing
  formal transition relation was altered.

This removes the duplicate passive catalogue decision, not the entire
Python LLMRuntime owner. Channel/presentation conversion is retained.
The independent resident graph and remaining phase gates are still open.

### Generation-owned native cache declarations (efe3a9f9, model host ABI 125)

The strict catalogue now prepares and commits its immutable declared
cache-policy snapshot with the same generation as endpoint identities.
The cold converter contributes the existing open prompt-cache options,
provider and base URL, never credential values or a second provider
policy. The native owner supplies the legacy-compatible origin and
generation fields and preserves open JSON values; model-specific
interpretation remains in the assembly/shape images. Missing cache
declarations in explicit legacy low-level fixtures cannot author a
native cache receipt. The strict production configuration always
contributes the declaration and requires the new contract.

`snapshot_turn_settings()` consumes the same native catalogue settings
receipt for both effort and cache policy, with no second cache snapshot
read or Python reconstruction. Standalone cache-policy reads use
`MODEL_CATALOGUE_CACHE_SNAPSHOT_ENABLED=1` and the exact committed
generation. A pending selection cannot change that declaration; direct
cache reads are still valid while settings capture correctly refuses
its pending transaction. Candidate catalogue refusal cannot publish a
new snapshot. No new routing, generation, permission, or state-machine
transition is introduced.

Evidence from the rebuilt passive-owner overlay:
- 239 focused endpoint-configuration, selection, effort, cache-policy,
  native model and inspection regression cases passed before the final
  pending-selection clarification.
- **337 tests passed on the final rebuilt image**, covering selection,
  effort and all four strict-native/independent shape SDK corpora.
  The native cache case additionally checks failed candidate retention,
  detached DTO mutation, generation replacement, independence from
  mutable facade config and no second policy read in turn-settings
  capture. It compares the refreshed public cache values against the
  independent `27874658` legacy process.
- The final pending-selection regression verifies the prior cache facts
  remain identical while a local settings capture returns busy.
- C++ exception-disabled catalogue CTest passed, with arbitrary
  nested/large-integer JSON values, old and new generations, invalid
  declarations and missing legacy declarations. Unsuppressed Memcheck
  reported 0 errors, 0 definite/indirect/possible loss; 200 bytes retained
  by the Lease-backed JSON reader.
- Projected overlay mypy: 120 selected source files passed. Existing
  formal transitions were not altered; no new TLC model is claimed.

The actual final extension depends on `libpal_native_model_host.so.125`.
Extension SHA-256
`88ae06d85a0ccb0c83161436fcd89b750e6b89bd702620654efdcae0569e6deb`;
host SHA-256
`b6fb190fc6fd0fa588181f698e2babe6b5433ba9aa3f797a9238b6e9aab10b69`.
This is another real native model-owner configuration boundary, not
completion of the remaining high-level turn/model/Resident Owner gates.
No live runtime activation or remote CI was performed.

### Committed public model metadata (51e0ed93, model host ABI 126)

The strict native catalogue now publishes the public model instruction,
effort and replay presentation facts with the admitted configuration.
The new passive receipt includes the exact generation, committed
selection and requested endpoint metadata. Candidate preparation
requires the ordered replay presentation to contain exactly the
existing admitted guard set, without duplicate rows. No replay guard
or provider invocation behavior is changed. Public metadata reads
consume the committed facts instead of re-querying the bound strategy
or reconstructing compatibility in Python. The presentation facade
still joins the corresponding endpoint DTO by identity.

Evidence from the rebuilt passive-owner overlay:

- **333 focused tests passed**: native selection service, native binding
  policy and native effort batch. The new committed metadata regression
  includes invalid candidate retention, stale generation, absent and
  explicitly selected endpoints, independence from facade order and
  previous Python policy readers, and missing presentation refusal.
  The pinned independent legacy process (27874658) matches public
  payloads after excluding the intentional native projection marker
  and the native append-relation field if absent on the legacy side.
- **320 strict-native and independent SDK shape tests passed**.
- Exception-disabled standalone catalogue CTest passed. It checks
  ordered binding facts, wrong-set refusal without publication, stale
  and missing endpoint reads, and missing legacy declarations.
- Unsuppressed standalone Memcheck: zero definite, indirect or possible
  loss, zero memory errors; 200 bytes still reachable from the
  Lease-backed JSON reader. No whole-resident leak verdict is claimed.
- Projected overlay domain mypy: 120 source files passed.
- No change to generated transition topology; no new TLC proof is claimed.

The actual built extension links `libpal_native_model_host.so.126`.
Host SHA-256
`8d33859e01cdbd2e884479c0ab2f977b10c99a0da35f04b56eb7311170a45c3e`;
extension SHA-256
`e3a156fc9fa66c4a3946ca672e9e010249637c2d9b5df018450a02cf93e9544b`.
These tests establish a passive catalogue ownership change, not a
fully independent native Resident or an updated whole-process
performance result. No live activation or remote CI was performed.

### Direct detached native memory metadata restoration (606c8c00)

`PERSISTENCE_MEMORY_METADATA_OWNER_ENABLED=3` adds direct packed
checkpoint restore to the existing resident-affine metadata owner.
The same checkpoint decoder and owner validation prepare a complete
native candidate before publication. The Python adapter sends a
bounded header (history body remains opaque) and consumes only the
typed status; it does not construct an intermediate compaction receipt
ledger or send a second replace command. Both opaque legacy projection
and retired projection validation retain the existing explicit modes.
No dispatch, authorization, state-machine relation, or schema changes.

Evidence from the rebuilt passive-owner overlay:

- **149 memory/metadata/cold history/mapped journal/archive checkpoint
  tests passed; 26 runtime state/manifest/profile tests passed.**
  The detached restore regression forbids the former codec DTO reader,
  with_snapshot and typed replace path. Invalid metadata or retired
  projection values leave the live owner unchanged. Recovered ledger
  fields match the independent pinned legacy 27874658 process.
- The private mapped startup fixture recovers nonempty metadata and
  interrupted history with the old materialization routes forbidden,
  for both exact and readable older schemas. No live user process or
  actual external provider is involved.
- Exception-disabled standalone CTest passed, including malformed
  packed wire, invalid receipt, wrong thread/version, normalization and
  prior candidate retention. Unsuppressed Memcheck: all 427 allocations
  freed, 0 bytes in use, 0 errors.
- Projected overlay contract mypy: 120 selected source files passed.
  No topology change; no fresh TLC claim.

Actual extension SHA-256
`857805a857ab51e4380b305c9b3cad4be15dca087f7102b13264f28bf31b2623`.
The ledger remains a passive native owner. This removes the restore
round-trip, not the Python outer snapshot coordinator or all of the
checkpoint capture DTO boundary. No new performance claim or live
activation is made.

### Detached native memory metadata capture (ddbb2102)

`PERSISTENCE_MEMORY_METADATA_OWNER_ENABLED=4` now captures an
immutable owning write value directly from the resident-affine ledger,
with the existing typed history cut facts. Portal holds a detached
capsule; the journal converter copies an owning native write value into
the existing FF storage operation. Neither a naked borrow into the
live ledger nor a mutable Python copy survives the boundary. Explicit
portable tuple fixtures remain admitted by the same schema writer.
The normal native checkpoint and archive capture no longer read the
whole ledger as CompactionReceipt DTOs or re-author WriteQuery in Python.
A later owner mutation or owner destruction cannot change the capture;
an explicit portable reader can still serialize the detached value.
There is no change to existing journal admission, reference protections,
effect ordering, authorization or generated lifecycle topology.

- **177 focused tests passed:** native metadata owner/codec, cold history,
  mapped journal, native archive checkpoint, runtime state, native
  manifest and profile. The real journal fixture covers blocking and
  async storage, ordinary and archive capture, forbids both Python ledger
  export and WriteQuery authoring, and publishes the original captured
  state after live metadata advances. Portable journal reads match the
  established schema; unchanged writes and rebases retain prior
  behavior; duplicate metadata authority is refused.
- Explicit native capture tests cover owner mutation/destruction,
  wrong thread and version refusal, unattached cut and exact receipt.
  Native restore still matches the independent pinned legacy process.
- Exception-disabled standalone metadata driver passed CTest;
  unsuppressed Memcheck: all 622 allocations freed, 0 bytes at exit,
  0 errors.
- Projected domain contract mypy: 120 source files passed.
  No generated state-machine relation has changed.

Actual extension SHA-256:
`78b5d57218628b8fe359eb30e8a3d9f61b3b28f4158212e37cb8a5327b4e8f94`.
This closes both normal capture and restore DTO round-trips for the
metadata ledger, not the entire native checkpoint coordinator.
No live activation, full resident completion or performance claim.

### Native prompt contribution identity registry (98196f0c)

Native bootstrap now requires `PROMPT_FRAGMENT_REGISTRY_ENABLED=1`.
The passive native owner owns contribution provider/module identities,
insertion order, duplicate refusal and exact withdrawal. The Python
adapter retains the actual callback objects and joins them by identity;
the native committed inventory, not callback-map iteration order,
determines prompt fragment collection order. Explicit portable profiles
retain their original registry. Contribution content and the existing
plugin lifecycle/action boundaries are unchanged.

An initial resident-thread-only Portal binding correctly refused
existing plugin teardown, which uses a Python worker after quiescence.
Two bootstrap shutdown regressions failed. The corrected binding
explicitly separates the resident-affine standalone value owner
from its existing-language adapter. The adapter uses the owning
interpreter's GIL and a shared-mode Lease for serialized synchronous
value access, without any new lock or thread. It does not release the
GIL during access and refuses an incompatible interpreter/free-threaded
adapter contract. No asynchronous callback or native thread borrows
the adapter value. Existing plugin lifecycle serialization is
unchanged; final native composition must bind the resident-affine
value owner directly.

Acceptance on the rebuilt extension:

- **89 focused tests passed**: native registry, portable prompt
  infrastructure, native layout, frozen preamble, native metadata
  owner and profile. The passive fixture compares five inventories
  against the independent pinned Python legacy 27874658 process;
  verifies duplicate refusal, exact withdrawal, empty buckets, native
  order despite callback-map reorder, and callback identity refusal.
- Corrected actual private bootstrap and shutdown pass, including
  the prior two failed tests. The worker withdrawal fixture tests
  the same interpreter serialized boundary. No live Pal activation.
- Exception-disabled standalone layout/registry driver passed CTest,
  including direct wrong-thread and version refusals. Unsuppressed
  Memcheck: 88 allocations, 88 frees, zero live blocks or errors.
- Projected contract mypy: 120 files passed. No generated state
  machine changed.
- Actual architecture gate: 13 passed, 1 failed. A full SCC comparison
  using the unchanged test's AST import rules found the same 13-node
  File subsystem SCC before and after this change, not a new cycle.
  This does not certify the repository-wide no-cross-module-dependency
  completion gate.

Actual extension SHA-256
`b5f4d22bbdd5edd6ce4e27935040c73551a0c31892978092a54e3376a6e82c90`.
Neither the independent full native prompt/turn owner nor the complete
plugin lifecycle owner is claimed. No full-resident performance result.

### Detached checkpoint recovery ledger envelope (d2645524)

`RESIDENT_MANIFEST_ENABLED=5` and
`PERSISTENCE_MEMORY_METADATA_OWNER_ENABLED=5` complete the ordinary
native cold recovery ledger boundary. The admitted envelope detaches
L1 records and the entire remaining memory ledger (including unknown
fields and historical retired projections) before converting the
module shell to Python. The small history root, when present, remains
the history owner's explicit descriptor. The same original native
reference inspector, protection order, candidate preparation and
publication transaction are retained. The detached ledger goes
directly into a new native metadata candidate without Python
unpack/pack, and its dedicated contract rejects embedded L1 or a
second history root. The explicit whole-envelope reader remains
available for portable schema fixtures. No durable format or
generated lifecycle topology change.

- **183 focused tests passed**: native manifest, metadata owner and
  codec, cold history, mapped journal, archive checkpoint, runtime
  state, profile and native prompt registry. The native manifest
  fixture retains opaque unknown fields in the ledger, not the shell;
  the owner refuses these and malformed retired projections instead
  of silently discarding them. Duplicate shell/ledger authority,
  reserved L1/root fields in the detached ledger and wrong owner
  composition are explicit refusals without live publication.
- The private mapped startup fixture recovers nonempty ledger and
  history for exact and readable older schema, forbidding both the
  previous Python metadata header encoder and decoder. Its shell
  inspection allows only the cut descriptor; original reference
  protection still precedes candidate preparation.
- Independent wire comparison against pinned legacy 27874658 used
  matching packed input (12 turns, 96 messages, 1,024 bytes per
  message) and verified all 116,396 common output bytes; parity true.
  This small workload is semantic evidence only, not a performance
  improvement or whole-process memory claim.
- The two exception-disabled manifest and metadata owner CTests
  passed. Unsuppressed Memcheck: 7,485/7,485 and 686/686
  allocations/frees respectively, zero live blocks and memory errors.
- Projected contract mypy: 120 source files passed; authoritative
  broader File subsystem typing and architecture debt remains.

Actual extension SHA-256
`2ad5623f3a5c3be15dc6b347435e039c6af32691418618fd29f813e8b0fc0fa5`.
No live activation, full resident completion or new TLC claim.

### Complete committed public model presentation (290d2131, model host ABI 127)

`MODEL_CATALOGUE_METADATA_ENABLED=2` joins the complete public metadata
presentation to the existing committed model policy receipt. The cold
spec adapter provides display limits, modality lists, stream/tool/vision
flags, ordered thinking levels, and the opaque already validated open
capability document. The native candidate checks the typed presentation
shape and its consistency with declared effort and vision facts. Display
limits use exact decimal spelling; the opaque capability JSON is kept
lossless rather than converting large values to native floating point.
The detached Python presentation adapter decodes the document but does
not resolve the endpoint, re-evaluate provider strategy, or derive actual
admission. The existing replay guard and all provider operation behavior
are unchanged. Legacy explicit low-level declarations cannot provide
a complete public metadata receipt.

- **391 focused tests passed**: native selection, binding policy,
  effort batch and endpoint configuration service. The new receipt
  test forbids resolver and strategy reads, native-direct
  recomputation and output-limit calculation after publication.
  A removed or mutated presentation DTO cannot change committed
  metadata. Invalid candidate facts are refused without publication.
  A catalogue refresh publishes the changed facts together with its
  new generation; the old generation refuses. The added refresh
  assertion passed in a separate focused rerun.
- Independent legacy 27874658 compares public metadata for selected,
  explicit, and absent routes. An open catalogue value of 2^1200
  survives exactly (no numeric narrowing); intentional native
  projection/explicit effort-relation fields are accounted separately.
- **320 strict-native and independent SDK shape tests passed**.
- Exception-disabled standalone catalogue CTest passed, covering
  typed presentation mismatch and opaque large numeric lexemes.
  Unsuppressed Memcheck: 0 definite/indirect/possible loss,
  0 errors, 200 bytes retained by the existing Lease JSON reader.
- Projected contract mypy: 120 source files passed. No formal topology
  change.

Actual extension links `libpal_native_model_host.so.127`.
Host SHA-256
`6a029166aab92dba3a49ce0d44595014d461f3473f56f08a2ab8304fb00a8d6c`;
extension SHA-256
`4986e1cb13107ed1e8cf68efeecfff55ad9fa9ea954997a90e7db4ba63b4d4fc`.
This closes the read-only public model metadata join, not the whole
native model invocation/turn owner. No live activation or performance
claim.

### Complete passive native catalogue inventory (75ca3f97, model host ABI 128)

`MODEL_CATALOGUE_VIEW_ENABLED=2` and
`MODEL_CATALOGUE_METADATA_ENABLED=3` publish the complete public
inventory and detailed metadata in one admitted catalogue generation.
The native descriptor validates the public list-only fields and joins
them to the already checked model identity and presentation limits.
The inventory receipt contains only the previously exposed inspection
fields, not URLs, credential references, authentication or opaque
capabilities. Python constructs a detached NativeEndpointPresentation
DTO, which is deliberately not a usable endpoint binding. It no longer
joins, orders or filters the Python resolver inventory on this read.
This does not change any provider invocation, route admission or
replay guard.

- **405 focused tests passed** (selection, native binding/effort,
  endpoint configuration and usage); **320 strict/independent shape
  corpus tests passed**. An additional 4 focused final regressions
  passed with non-default display name, signed priority, vision flag,
  missing/mutated Python resolver inventory and explicit generation
  refresh, verifying updated metadata and list together. Independent
  Python legacy 27874658 matches the public inspection payloads.
- Exception-disabled standalone catalogue CTest passed with exact
  signed priority and no credential/URL/capability fields in list.
  Unsuppressed Memcheck reports 0 memory errors and 0 definite,
  indirect or possible loss; 200 bytes remain reachable in the
  existing Lease-backed JSON reader.
- Projected domain mypy: 120 files passed. Actual import/port gates:
  13 passed, 1 existing File cycle failed; complete SCC inventory
  unchanged (9 nodes, 21 internal edges). No formal topology change.

Actual extension depends on `libpal_native_model_host.so.128`.
Host SHA-256
`cc84d32f5d7c06607d2e619fd0d4a3797b2dd31499d3ea7dbed5cae0d1ce2df3`;
extension SHA-256
`f9b9059e1301de69ccd306605d513da8675c6ed44adfbdaebf198ab15ef795db`.
This completes the passive metadata/list read boundary, not the
remaining high-level Model Service generation/compaction owner.
No live activation, full-resident acceptance or performance claim.

### Packed History recovery codec and independent cold owner graph

Implementation: acd7eae1. Rebuilt the existing ABI 128 checked
exception-disabled extension and independent turn-table driver in
build/native-cutover-channel-record (scoped frozen overlay
build/native-cutover-source-f101cfff).

- CTest 3/3: native_turn_table_test, native_checkpoint_owner_graph_test,
  native_history_shape_repair_test. The new private fixture uses an
  authenticated journal, manifest, metadata owner and real History
  candidate; typed root versus prior text adapter produces the same
  prepared stamp and published records. Authenticated malformed cut and
  ledger, packed decode refusal and abort are exercised.
- Focused pytest 254 passed, no skips (History, Memory metadata, manifest,
  runtime state, resident checkpoint, independent legacy cold record
  comparison).
- Memcheck of --checkpoint-graph: 15,099 allocs / 15,097 frees, zero
  definite/indirect/possible loss, 200 bytes still reachable (Lease
  cache), zero invalid-access errors. ldd contains no libpython.
- No formal topology change. No live activation or full resident
  acceptance; the Python outer restore coordinator is still present.

### Skill/prompt provenance owner track

Implementation 15dee4c6. Rebuilt the exception-disabled checked IR,
extension, host, all four shapes, model assemblies and test fixtures
in build/native-cutover-channel-record (scoped source overlay
build/native-cutover-source-f101cfff).

- Focused pytest **378 passed**, no skips: canonical IR including 12
  new round-trip/type cases, real native strict model fixtures, History,
  previous ABI refusal, independent legacy wire/cold-record differential,
  L/R projections. Existing forged authored-context guard still refuses.
- CTest **10/10**, including actual four shape images, SDK and image
  corpus, shape validation, cold owner graph and history repair.
- All four shape lifecycle Memchecks zero definite/indirect/possible
  loss and access errors, 5,582 still reachable bytes per image.
  Standalone table Memcheck 811,509 allocs / 811,507 frees, zero
  definite/indirect/possible loss and access errors, 4,424 reachable.
  No whole-process leak-freedom claim.
- Actual extension and all rebuilt shape images link IR SONAME 32.
  Prior ABI 91 shape fixture was retained with IR SONAME 31; the new
  host rejects the old shape before mount. New compatible assembly
  and common strategy are provided in this fixture to isolate the
  shape ABI refusal from missing image paths.
- Extension SHA256 24f2803550f294bb84f2fdd50e4a72c347d73ce128c50bc181abf2dd8e4fa8b3;
  host SHA256 7625ebef38637cf70187f09bf85ee691a8e5045b37066f0b67fe37cc172a52b3;
  IR SHA256 5c7c5f3d8ef051d7f00626dcd47f65165581b8a77843d688f5a08a7c4c00cd8d.
  No formal topology change; no live activation.

### Complete native packed HistoryRoot detachment

Implementation 7c762f06. Scoped source overlay
build/native-cutover-source-f101cfff, artifact
build/native-cutover-channel-record (IR SONAME 32, host SONAME 129,
manifest feature 6 and History cold-record feature 5).

- Focused pytest **205 passed**, no skips: manifest and legacy coercion,
  cold record restore, exact owner refusal, native profile flags, archive,
  memory metadata, identity repository/projection, runtime state and
  checkpoint, pinned legacy cold-history differential. In particular
  the native detached recovery test forbids Python root conversion.
- CTest **6/6**, real journal, native manifest, identity repository,
  History table/repair and native checkpoint owner graph.
- Native checkpoint graph Memcheck 15,269 allocs / 15,267 frees,
  zero definite/indirect/possible loss and errors, 200 reachable bytes.
- Projected mypy contracts **120 files**, zero errors.
- Executed the existing independent resident oracle's run_checkout
  harness against the pinned legacy checkout and scoped native build
  source, using separate private roots, fresh host startup, two user
  turns and a think command, shutdown/restart, a third turn, local
  SSE fixture and exact conversation marker checks. Both return
  (3, gpt-6.2-sol, {effort: low}). This is a direct harness run with
  a projected build overlay, not a claim of the clean-source pytest
  fixture's provenance gate or of the remaining full resident cutover.
  Log: checkpoint-root-owner-private-restart.log.
- Extension SHA256 2013d908f1702c8d1e6c23f256d698f8fa85a2a405765d2c7325e4d67d8f9334.
  No new state topology, no production activation.

### Typed cold history reference receipt

Implementation 04a28453, scoped source overlay
build/native-cutover-source-f101cfff and extension in
build/native-cutover-channel-record, Manifest feature 7.

- Focused pytest 116 passed, no skips: native manifest, cold restore,
  memory ledger, resident checkpoint, profile, complete history.
  New actual native receipt test forbids legacy dictionary conversion
  on canonical refs and checks original reference inventory parity,
  dedup order and exclusion of unrelated structured fields.
- Standalone cold record and independent legacy differential 39 passed,
  no skips. Typed inspector legacy export preserves original values.
- CTest 3/3: native table, cold checkpoint graph, real shape repair.
- Native checkpoint graph Memcheck 15,221 allocs / 15,219 frees,
  zero definite/indirect/possible loss and access errors, 200 reachable.
- Scoped mypy contracts 120 files, zero errors. Existing private
  socket restart harness passed native startup/two user turns/think/
  shutdown/restart/third turn using only synthetic local fixture.
- Extension SHA256 61c9b7e99c74ef703ae40433a8255de53c6060e8d9ae72d99facafe2a517330b.
  No topology change, production activation, or full-resident claim.

### Native published continuity identity

Implementation a66dcaf3. Checked exception-disabled native extension
in build/native-cutover-channel-record, scoped source overlay
build/native-cutover-source-f101cfff, history cold record feature 6.

- Focused pytest 329 passed, no skips: native TurnTable, cold import,
  native compact install, frozen span, HistoryRoot authority, archive,
  native profile, continuity L/R and runtime snapshot manifest. New
  test changes the summary through direct native publication and confirms
  the Python view reflects it; unchanged identity must not read a record.
- Independent standalone CTest 3/3: table including summary index
  prepare/publish/abort/replace/reset/cold, checkpoint owner graph,
  actual shape repair.
- Standalone table Memcheck 813,351 allocs / 813,349 frees, zero
  definite/indirect/possible loss and access errors, 4,424 reachable
  (same two cache allocations as the prior standalone table run).
- Scoped mypy 120 files zero errors; native private socket host start,
  conversation, think update, shutdown/restart and follow-up pass the
  previous independent harness's concrete expected observations.
- Extension SHA256 24abbb2f81be4220161d8fb4e6326ce5689085a3b404d19779becfd0084b613e.
  Existing generated record publication topology unchanged; no live activation.

### Native summary presentation

Implementation c54e4403, checked source overlay
build/native-cutover-source-f101cfff and build
build/native-cutover-channel-record. History cold-record feature 7.

- Focused pytest 359 passed, no skips. Covers native table/compact/
  freeze and history owner, manifest/cold restore/legacy summary,
  ordinary native L/R postcompact projection and portable behavior.
  New tests forbid the general Python message decoder on native cold
  summary restore and full turn reads on exact native summary view,
  verify Unicode/old markup and legacy metadata spelling, and compare
  good/bad native window summary outcomes to the portable profile.
- Standalone CTest 3/3: native table (read identity/current/retired
  token), actual cold graph and shape repair.
- Standalone table Memcheck 813,272 allocs / 813,270 frees, no
  definite/indirect/possible loss or invalid access errors, 4,424
  reachable bytes in the existing two cache allocations.
- Projected mypy 120 files, zero errors. Extension SHA256
  44d3111e2fd02ac6209ef941af68d4fca9b9705246e89e0f02ee55cc63aef5b5.
  No new state topology, no production activation or full-resident claim.

### Native L1 section and instruction ledger

Implementation 5938bb0e. Scoped checked source overlay
build/native-cutover-source-f101cfff and build
build/native-cutover-channel-record, prompt surface contract 2.

- Focused pytest **222 passed**, no skips: native prompt layout and
  fragment registry, native TurnTable, frozen preamble, runtime prompt
  facts and prefix stability. Cold and warm native inventories match
  complete-layout views; the test forbids a second native grouping/
  surface operation and checks warm instruction bodies are absent.
  Older surface contracts 0 and 1 refuse at construction.
- Standalone native_prompt_layout_test 1/1, including invalid cold and
  warm body inventories and section/opaque state placement.
- Standalone layout driver Memcheck: 129 allocations, 129 frees; zero
  bytes in use at exit, zero errors. Scoped mypy 120 source files,
  zero errors.
- Existing private socket host synthetic provider: ordinary conversation,
  think change, clean shutdown/restart and follow-up return the recorded
  observation (3, gpt-6.2-sol, effort=low). Not production dogfood.
- Extension SHA256
  c64e6f803183b62ba5efcbe943b84390f8108b4490fa5f317b039c9e827eaaa9.
  No new state topology, no disk or model DSO ABI change, no activation.

### Independent detached native Memory/History preparation

Implementation fcb9667e. Checked source overlay
build/native-cutover-source-f101cfff. Existing rich checked build
build/native-cutover-channel-record:

- CTest 7/7: bootstrap config, authenticated checkpoint, new complete
  Memory/History preparation command, runtime config, native TurnTable,
  checkpoint owner graph and actual history shape repair. The new graph
  calls the real composition on authenticated journal receipts and
  compares exact records and cut to the existing recovered table.
  Invalid cut or ledger, legacy reference, unregistered replay shape
  and missing-root promotion are explicit cases; canonical reference
  evidence is retained but no referenced file is opened.
- Existing minimal bootstrap Release profile build/native-cutover-bootstrap
  (without full owner/IR): 3/3 configuration and journal CTests.
- Fresh independent Release build/native-cutover-bootstrap-recovery
  (APP=OFF, LIVE=OFF, HTTP=OFF, BOOTSTRAP=ON, RESIDENT_OWNER=ON,
  IR=ON, MODEL_NOEXCEPT=ON, Lease checks enabled). Built pal-native with
  no Python runtime in the graph, then passed the same real CLI
  encrypted base/delta and descriptor refusal fixtures using invalid
  Python paths. No undefined CPython symbols or libpython dependency.
  Binary SHA256:
  99cf10638404a1cba8e24dcc2e6deba21fe1cc5f4b355e58aef7858d857dd9a0.
- Memcheck of rich checked actual CLI: 7,338 allocs / 7,336 frees.
  Of independent native graph test: 29,030 allocs / 29,028 frees.
  Both report zero definite/indirect/possible loss and zero errors;
  200 bytes still reachable in the existing two Lease cache allocations.
- Cold preparation only. No Python API/extension version change, no new
  formal state relation, no full runtime restore claim or live activation.

### Independent actual native ModelHostPort consumer

Implementation 1fae21fc, source overlay
build/native-cutover-source-f101cfff, rich checked build
build/native-cutover-channel-record (same IR SONAME 32, host SONAME 129).

- Focused pytest 52 passed, no skips, for actual model host and native
  API-key access fixtures. Updated the stale request-metadata refusal
  expectation to verify the actual identical provider body while keeping
  the expected-wire and binding refusal cases. New independently authored
  native ActiveInput fixture refused stale catalogue and missing measured
  active pin, sent exactly one ordinary text request, and joined the
  complete terminal receipt. Exact completion wire user text and
  max_tokens=64 verified.
- CTest 4/4: model settings store, usage ledger, catalogue view and actual
  shared host delay lifecycle.
- Independent Release build/native-cutover-bootstrap-recovery with
  APP=OFF, LIVE=OFF, HTTP=ON, checked IR/model NOEXCEPT and Lease
  enabled. The shared host and actual port driver, default/common
  strategy and three required shape images built. Independent driver
  CTest 1/1; selected provider/replacement/retry fixtures 5/5, synthetic
  API-key standalone fixture 1/1. Both exact typed tests rerun on the final
  fixture. Invalid Python paths in the independent typed driver process;
  no libpython/undefined CPython symbols in driver or shared host.
- Actual typed independent driver Memcheck: 6,910 allocations, 6,906
  frees. Zero definite/indirect/possible loss and memory-access errors,
  528 bytes still reachable (four Lease caches).
- Independent driver SHA256
  907d770a63289d70bede5cc030a14fd38f3a3b94e26dc75a396044a8c1715b29;
  actual shared host SHA256
  7625ebef38637cf70187f09bf85ee691a8e5045b37066f0b67fe37cc172a52b3.
- Existing private socket host synthetic provider conversation,
  think change, shutdown/restart and follow-up retain the observed
  tuple (3, gpt-6.2-sol, effort=low). No new state topology, ABI change,
  real provider operation or production activation. Whole resident
  compatibility and independent graph are still incomplete.

### Native nonblocking model operation receipts

Implementation 0c0942e9, scoped checked source overlay
build/native-cutover-source-f101cfff, rich build
build/native-cutover-channel-record and independent build
build/native-cutover-bootstrap-recovery, IR SONAME 32 / model host
SONAME 129 (additive native port symbols).

- Focused pytest **54 passed**, no skips: actual model host, typed
  synchronous and two asynchronous model-only synthetic provider
  paths (ordinary JSON and SSE), existing poll/transport/generation
  lifecycles and native API-key fixtures. The new native consumer
  awaits libuv readiness and takes exact operation tickets; checks
  capacity, wrong owner, cross-host/stale tickets, stale catalogue,
  absent measured active pin, cancellation/physical join, unread
  shutdown receipt, exact text/delta and one actual provider request.
- Rich CTest 5/5, independent CTest 2/2 (including deliberately
  abandoned exact operation receipt after producer join); independent
  selected typed/replacement/retry 7/7 and synthetic API-key fixture
  1/1. Independent APP/LIVE disabled and HTTP enabled.
- Pinned Jacquard generated ModelObservationSlot relation conformance
  and actual TLC 4/4: ModelObservationSlot, ModelObservationSafety,
  ObservationReclaimSafety and NativeOperationReceiptSafety.
  Removing the consumed=joined guard produces the expected bounded
  NoOverlappingOperation counterexample. These are declared topology
  and receipt safety properties, not verification of arbitrary C++
  payload guards.
- Independent async SSE driver Memcheck: 7,222 allocations, 7,218
  frees, zero definite/indirect/possible loss or access errors; 768
  bytes still reachable in four Lease caches. Binary SHA256:
  driver c3c6a8b98b801aa54cfe729d3b36c1d6f140ab4b51af371429f9bf73ecf374bf;
  shared host d5c071b7d9e89191a7127866269c777931e2b637fb5c4ccde420bf39fab136fe;
  rich extension 6b01bd9f5bda3b0ef29f76bc4dd7852c8fb649a0abedd5f0f36c2eb075877ad5.
- Existing private socket host synthetic conversation, think change,
  shutdown/restart and follow-up retained observation (3, gpt-6.2-sol,
  effort=low). No live activation or complete runtime composition.

### 2026-12-07 — Native Memory checkpoint owner (1fcd80df)

- Rich targeted pytest: 354 passed, no skips; HistoryCut/facade,
  native profile, metadata, cold history, frozen span, history authority,
  manifest, turn table and resident checkpoint. Rich CTest 6/6,
  independent APP/LIVE-off CTest 1/1. Scoped overlay mypy 120 sources.
- The independent driver uses actual encrypted FF storage receipts;
  verifies base, delta, unchanged checkpoint, stale writer, authenticated
  restart, direct cut diagnostic, exact ticket and table identity,
  explicit reference refusal and failure invalidation.
- Generated journal phase and slot relations conformed; actual pinned
  TLC seven models and fourteen expected mutants, including new
  NativeMemoryCheckpointSafety and missing graph/clean receipt guards.
  These are bounded companion invariants, not arbitrary C++ proof.
- Independent driver Memcheck: 26,017 allocations, 26,015 frees;
  zero definite/indirect/possible loss or access errors, 328 bytes
  still reachable in two Lease caches, unsuppressed.
  Driver SHA256 ed619c27f7f17d4ca1dd729fb65a26c2d7d9b0e3aeefbdc38a625a566882d3d8;
  rich extension a17c57baf33fc48023812825e336b7c1743bed36ac1a16ee27992158bfca62af.
- Private socket/restart fixture retained observation
  (3, gpt-6.2-sol, effort=low). Scope is Memory-only and no-reference
  persistence plus existing compatibility facade; full resident graph
  checkpoint and production activation remain open.

### 2026-12-07 — Native retained prompt / model / memory (30f8a917)

- Rich targeted pytest 353 passed, no skips: History, frozen span,
  prompt fragment/layout, cold history, profile, visibility, authority,
  boundary/admission, Memory metadata and resident checkpoint.
  Rich CTest 5/5; independent CTest 2/2. Independent selected model host
  and actual new composition JSON/SSE tests 5 passed.
- Actual independent ModelHostPort, History owner and FF checkpoint
  libraries, APP/LIVE disabled, exception-disabled compilation and no
  CPython link. Private explicit text conversation verifies exact
  settled pin reuse across R replacement, wrong table/selection and
  mismatched active pin refusals, preservation of model refusal,
  authenticated restart and unchanged prior provider wire prefix.
  Exactly two provider requests; no tools and no automatic resubmission.
- TurnPublication generated relation conformance, actual pinned TLC
  five existing bounded models and fifteen expected mutants; new
  projection freshness guards are directly exercised by the C++
  consumer, not claimed as arbitrary C++ verification by TLC.
- Independent stream restart Memcheck: 22,261 allocs, 22,257 frees, 2,119,681 bytes allocated.
  Zero definite/indirect/possible loss or access errors;
  528 bytes still reachable in four caches (unsuppressed).
  Driver SHA256 312fc8190368d43149d95751e55b5eef22b883db4587a2426ffc07e4048289dd;
  rich extension 4a777e3e77c25d82685a51180730bb65770039a80a616a750139f3025f0aed06.
  This is not whole-resident acceptance or production activation.

### 2026-12-07 — Native fixed prompt epoch (3118f38c)

- Rich targeted pytest 303 passed, no skips: native table, layout,
  fragment registry, frozen preamble, prompt lifecycle/infrastructure,
  repository guidance, cold history/span, independent JSON/SSE restart.
  Rich CTest 5/5; independent CTest 2/2 and selected five model/consumer
  tests passed. Independent legacy renderer subprocess for both JSON/SSE
  verified exact system/developer instruction markup before shape merge,
  using pinned checkout 27874658.
- New native epoch library participates in the actual independent
  model/history/checkpoint composition. No hand-authored prompt metadata
  or CPython business owner. Cold abort does not pin; warm system/persona
  body omission, stable pin reuse with changed dynamic guidance,
  explicit runtime reminder placement, ordinary promotion preserving
  epoch, and changed compact-generation observation refusing stale
  preparation. Invalid author/UTF-8 inputs typed refused. The cut
  generation exercise is a detached authority test, not physical compact.
- Generated HistoryCutTxn and TurnPublication relation conformance
  checked. Three actual TLC models and five expected mutants;
  PromptEpochSafety cross-owner companion rejects missing epoch guard,
  missing active revision guard and warm thaw. Bounded invariants,
  not a proof of arbitrary C++ guards or physical history.
- Independent stream restart Memcheck: 27,898 allocs, 27,894 frees, 2,567,967 bytes allocated.
  Zero definite/indirect/possible lost bytes or access errors;
  528 bytes still reachable in four caches, unsuppressed.
  Driver SHA256 7786d1e28e8bdba15687d14985719a3448399b1700bf4678777d99af749f7c42;
  rich extension 0ab304122cb909c469225715e99229e45ed24a148a5d72ee4406cd1c20b0685c.
  No whole-resident activation or acceptance claim.

### 2026-12-07 — Native ordinary-dialogue owner (e5e0cb3e)

- Rich focused pytest 317 passed, no skips: native History/table,
  cold restore, Memory metadata, prompt layout/epoch, resident
  checkpoint and new actual independent dialogue and prompt composition.
  Rich CTest 7/7. Independent APP/LIVE-off dialogue tests 4/4, active
  restore CTest 1/1. The private fixture drives only libuv readiness and
  explicit human text; actual model/History/Prompt/checkpoint lifecycle
  resides in the new native library, with no CPython link.
- Ordinary JSON/SSE: exactly two provider requests, one clarification
  superseding an unsubmitted preparation, native prefix promotion,
  authenticated restart and byte-equivalent prior prompt/history
  prefix. Stale exact ticket, foreign owner, busy closure and stop
  during persistence refused.
- Failure sequence: stale catalogue and stop before submit send no
  provider request; actual 429, unsolicited response and stop after
  admission each physically join, close/persist history and do not
  automatically resend. Subsequent explicit user input and restart
  work. Duplicate input and stale epoch are refused. The actual
  concurrent-writer checkpoint conflict reports not_applied/stale,
  preserves the other head, fences further dialogue, and retains
  distinct accepted response and failed persistence evidence. Unfinished
  restored active record refused without changing its durable head.
- Pinned Jacquard generated DialoguePhase relation check and actual
  DialoguePhase/DialogueSafety TLC 2/2; bounded safety 1179 distinct
  states, five expected mutant counterexamples: wrong ticket, stale
  preparation, open after stop, accept without join and save without
  closure. The declared bounded properties are not proof of arbitrary
  C++ or full Resident behavior.
- Independent unsuppressed Memcheck: stream/restart 24,275 allocations,
  24,271 frees, 528 bytes still reachable; failure/restart 53,194
  allocations, 53,190 frees, 656 bytes still reachable. Both zero
  definite/indirect/possible loss and access errors.
  Driver SHA256 e850804443b3316abca7a9e8a399d8185f7e0330fae2c2286b3a84bc25eead5c;
  rich extension 0ab304122cb909c469225715e99229e45ed24a148a5d72ee4406cd1c20b0685c.
  No production activation, external tool authority change or whole
  Resident acceptance.

### 2026-12-07 — Native dialogue controls and replay binding (956bb4fe)

- Actual independent APP/LIVE-off dialogue integration: 5 pytest;
  typed retained model host generation: 3 pytest, 33 deselected;
  CTest 3/3. Rich focused model, history, catalogue, projection and
  dialogue tests: 322 pytest (43 driver plus 279 edge regressions),
  no skips; CTest 6/6. Rich extension links actual host SONAME 130.
- Private human control fixture: separate settings observation,
  read-only cold/warm advice, exact confirmation, compatible same-model
  switch, incompatible cross-shape compact recommendation, stale permit,
  wrong selected route and conflicting mount replay options. No request
  on advice or rejected preparation. Actual three provider requests
  with high/low/low effort, prior fixed prefix retained; actual failed
  external SQLite CAS fences generation until settings recapture;
  encrypted restart preserves selected endpoint and low effort.
- Generated DialoguePhase relation conformance; pinned TLC 3/3,
  DialogueSafety 1341 and DialogueControlSafety 2406 distinct states.
  Nine expected mutant counterexamples, including wrong confirmation,
  incompatible confirmation, stale turn advice, and advice writing
  the setting. Formal properties are bounded; runtime guards and
  provider effects remain independently tested.
- Actual controls/restart Memcheck: 47,712 allocations, 47,708 frees,
  6,005,273 bytes allocated; zero definite/indirect/possible lost bytes,
  zero access errors, 656 bytes still reachable in four caches,
  unsuppressed. Independent driver SHA256
  24d119b4535ccc47234e9ca40786c27adbecccfe7cc52e926e8a0b468168f8fd;
  rich extension SHA256
  90fd9bef81dacf2286487cdcafcf84a721d42157ba82b74c9785ec2325601021.
  No whole-resident or production activation claim.

### 2026-12-07 — Bound cold endpoint source (66a520ca)

- Actual independent dialogue tests 5/5, selected prompt/model host
  5 pytest (33 deselected), CTest 4/4. Rich focused 43 driver and
  46 edge/strict/catalogue/settings/history-admission pytest passed
  (89 total, no skips), CTest 5/5. The edge extension links host
  SONAME 131; shape and IR ABIs unchanged.
- Candidate-level tests verify mandatory bound source, exact model
  identity, object options and replay agreement, owner/digest
  refusal, pre-commit invisibility, generation replacement and
  removal. Actual private dialogue control sequence mounts from the
  native catalogue without accepting a per-turn source; an invalid
  cold configuration leaves the current generation intact and creates
  no user history record. A valid replacement advances the generation,
  sends the new fixture header on the second request, and preserves
  correct history and selected effort on authenticated restart.
  The synthetic provider observes exactly three requests and source
  headers first/second/second; no tool surface.
- Reuses existing generated DialoguePhase and catalogue publication
  topology; the previous 3-model TLC and 9-mutant verification is
  unchanged. Structural and effect guards are tested separately.
- Unsuppressed controls/restart Memcheck 42,514 allocations, 42,510
  frees, 5,691,761 bytes allocated; zero definite/indirect/possible
  lost bytes and zero access errors; 656 bytes still reachable.
  Driver SHA256
  b4c19859fd680b8f8cc970932b1406667fb65d12c83d3764d6642f5c1159f49e;
  rich extension SHA256
  8a542ea726017a47be85bb77466f86919c5bb5244ff622d0cce3d80a2b5835d3.
  No complete production startup or activation claim.

### 2026-12-07 — Bound selection access (a39dc7e8)

- Actual independent APP/LIVE-off dialogue and prompt composition:
  7 pytest, CTest 5/5. Rich build 43 driver plus 61 edge/strict model,
  catalogue, settings, selection and history admission pytest, no skips;
  CTest 6/6. The rich extension links host SONAME 132.
- Cold candidate guard covers absent access, wrong assembly and URL,
  exact owner/digest, generation replacement and removal. Actual host
  test refuses an explicit mismatched access source and foreign bound
  selection before access/settings settlement; exact descriptor reaches
  the actual unconfigured settings guard. Existing private B/C switch
  and A compact recommendation, CAS conflict, hot configuration update
  and authenticated restart remain passing. The producer supplies no
  model hint or switch access descriptor; provider request fixture
  observes the same three model/effort/header sequences.
- Reuses the existing generated DialoguePhase and selection/publication
  relation; no new state transition. Previous three TLC models and nine
  mutants remain the bounded relation evidence.
- Unsuppressed controls/restart Memcheck: 42,723 allocations, 42,719
  frees, 5,718,007 bytes allocated; zero definite/indirect/possible
  lost bytes, zero access errors, 656 bytes still reachable.
  Independent driver SHA256
  875b2f4788ae4f62db37ddd9d90d37b401d61b6c143a1edf2a57f8308a4836d0;
  rich extension SHA256
  1c41adbeeafabd848c7f8727c2a5aeee65118049b5b8c00be05248c3f23f1f53.
  No production activation or whole-resident acceptance claim.

### 2026-12-07 — Native persisted endpoint declaration inventory (86594d24)

- Independent APP/LIVE-off actual ModelHost/IR/Dialogue tests 93 pytest
  and CTest 5/5. Rebuilt actual exception-disabled shape validation
  driver: 220 offline SDK-recorded scalar/batch/automatic/parser tests.
  Rich 129 driver/IR plus 61 strict/settings/catalogue/selection/history
  pytest (190 total), no skips; CTest 5/5. Rich extension links host
  SONAME 133, IR SONAME 32, unchanged image value layout.
- Separate pinned legacy repository creates the private real schema and
  endpoint rows for all four shapes; native Model owner reads them
  through its actual SQLite connection. Native public fields and raw
  capability meaning agree with legacy. The post-legacy image and
  discovery split is compared against the current Python specification.
  Exact wide opaque lexical values beyond double range retained, while
  invalid active numeric policy refuses. Malformed opaque syntax,
  escaped duplicate top-level keys, invalid surrogate, trailing input,
  invalid image/alias and levels/capacity refuse the whole inventory.
  Disabled invalid rows remain excluded from enabled-only reads.
- Unsuppressed Memcheck: valid inventory 2,687 allocations, 2,683
  frees, 523,175 bytes allocated; invalid inventory 2,034 allocations,
  2,030 frees, 477,140 bytes allocated. Both zero definite/indirect/
  possible loss and access errors; 528 bytes still reachable.
  Native Model driver SHA256
  c7ba3ed82558ae633db12e503fd2c54e5919e7bd1f5b99ce75e8c5cc0c07f8eb;
  IR SHA256 2a9cadafdc8ba61da5fda440b9d65b68d502cd8a9176ea598e0254de9c290a9c;
  rich extension SHA256
  3fd468bcdf66a5ba05b5622259fa582a9d7aa9c552f843019d7b855e54c0bfef.
- No new state machine or transition topology. Structural configuration
  read only; full assembly policy compilation, catalogue publication
  from persisted declarations, and production startup not yet claimed.

### 2026-12-07 — Selected native endpoint policy inventory (c23563e9)

- Independent actual APP/LIVE-off Model/Dialogue 9 pytest, 6 CTest
  (including rebuilt registry no-exceptions driver). Rich focused
  actual model/endpoint declaration, binding policy/cache, selection,
  settings, strict/history and dialogue tests: 417 passed, no skips;
  CTest 5/5. Rich extension links host SONAME 134.
- Separate pinned legacy repository creates real schema and four
  shape rows. Actual native selected SO route window, input maximum
  and standard allowance and durable replay origins agree with
  legacy; explicit image replay contract matches the later current
  Python contract. Exact raw stamp changes for discovery/display
  edits while semantic binding stamp stays constant. Registered
  assembly revision changes only affected policy stamps.
- Missing/duplicate registration and persisted selection mismatch
  refuse. Wrong image kind and wrong declared assembly identity
  refuse before description; actual SO refusal preserves its safe
  diagnostic. Disallowed effort vocabulary and output beyond actual
  physical capacity refuse the entire candidate. No settings writes
  or provider I/O. No new state transition.
- Unsuppressed Memcheck complete selected inventory 9,478 allocations,
  9,474 frees, 927,032 bytes allocated; refused inventory 8,362
  allocations, 8,358 frees, 850,200 bytes allocated. Both zero
  definite/indirect/possible loss and access errors, 528 bytes still
  reachable in four caches. Native driver SHA256
  354ba14ed36987bd3d92999d789d8808fde6be191ca4f3eac6e3c768b0096b16;
  rich extension SHA256
  b62b13323e291f4e022355e8ab81a890803ede5526eab54e599573328f5194d9.
  This is the actual cold compiler inventory; complete bound
  catalogue publication and independent production startup are
  separate remaining gates.

### 2026-12-07 — Persisted bound native catalogue (2d0565ec)

- Independent real APP/LIVE-off Model/Dialogue 11 pytest, 6 CTest
  (rebuilt registry no-exceptions test), 220 rebuilt offline SDK/DFA
  cases. Rich 47 driver plus 372 binding policy/cache, strict model,
  settings, selection and catalogue/history regressions (419 total),
  no skips, CTest 6/6. The initial rich mixed-artifact run started
  before the extension finished linking and correctly refused old
  ABI 92/93 image mismatch; the complete coherent rebuilt run passes.
  Actual extension links host SONAME 135; model images 93, IR 32.
- Actual stored catalogue publication: three SO descriptors checked,
  selected model's real cold strategy compiles access-reference options,
  cache policy, history/instruction facts and replay family. Native
  catalogue matches independent legacy accepted identities for same
  model, cross-model reviewed GPT family, credential isolation and
  historical alias, including active endpoint precedence. Invalid
  candidate preserves previous generation, stale update refuses,
  replacement invalidates old exact binding. Public wide-capability
  JSON remains exact.
- Actual private persisted Dialogue: C++ reads the same DB schema,
  sets existing synthetic secret-store access, commits bound sources,
  obtains current native binding, sends two ordinary local mock
  requests and observes exact synthetic Authorization and high/low
  effort. User confirmation of compatible endpoint switch after first
  generation persists, authenticated restart uses the selected endpoint
  and previous history prefix. No Python runtime business owner,
  model-generated tool call, automatic resend or external provider.
- Generated DialoguePhase conformance and actual TLC 3 safe bounded
  models/9 expected mutants rerun. No new state topology. Runtime
  payload/descriptor validation and publication tested independently.
- Unsuppressed Memcheck actual persisted dialogue/selection/restart:
  29,394 allocations, 29,386 frees, 3,244,486 bytes allocated; zero
  definite/indirect/possible loss/access errors, 2,548 bytes still
  reachable. Actual cold accepted/refused descriptor inventory:
  10,536/9,191 allocations, 10,532/9,187 frees, zero loss/access errors,
  528 bytes still reachable in each.
  Driver SHA256 86cfade80bea4547b8eaaafe2c9b6bc86c7edbd8e1f5f0f2593632b10224ccf3;
  model host driver
  f89058876fbb0e2461389d566b3b24f1e748b0a567055a116cd83cedfce9502f;
  rich extension
  000f207034f94390adae5670167e485c585c6b34828a3befedd25e216b002273.
  No production whole-resident activation or performance claim.

### 2026-12-07 — Actual independent dialogue executable (e302f9df)

- Independent APP=OFF, LIVE=OFF, BOOTSTRAP=ON, MODEL_NOEXCEPT=ON.
  `pal-native` links actual host SONAME 135 and IR 32; `ldd` shows no
  CPython or missing libraries. Isolated subprocess uses an invalid
  PYTHONHOME/PYTHONPATH and only the localhost synthetic provider with
  a synthetic credential; no actual provider or live runtime touched.
- 7 focused dialogue pytest, 6 CTest (configuration/checkpoint/restore,
  registry noexcept, prompt epoch, active restore), diagnostic-only
  minimal CLI 2 CTest. The initial CTest attempt lacked the independently
  configured checkpoint fixture executable; built that target and all
  six passed on the final binary. Prior generated Jacquard and actual TLC
  3 model/9 mutant verification unchanged (no transition edits).
- Actual CLI tests show fixed cold/warm advice, no generation on unknown
  commands or stale confirmation, explicit high effort, compatible
  switch confirmation, authenticated restart with low effort, exact
  earlier wire message prefix, and terminal HTTP 429 without resend.
  Malformed deployment/configuration and oversized stdin refused.
- Unsuppressed Memcheck on six separate CLI invocations: zero definite,
  indirect or possible loss, zero access errors. Successful first
  dialogue process 15,369 allocs/15,361 frees, 1,603,148 bytes allocated,
  2,548 bytes reachable; restart 18,161/18,153, 1,694,708 bytes allocated,
  2,548 reachable. Malformed startup 200 bytes reachable each; oversized
  stdin 528; terminal provider refusal 2,548. No suppressions.
  Final executable SHA256
  ca76892a96a1d8994a966bda04248f9e032937adde005c061d503cb04ee87bf6.
- No new state machine. Full production resident, compact, channel and
  extension acceptance, cross-version full workload performance and
  activation remain distinct gates.

### 2026-12-07 — Native compact source capture (38b16af3)

- Independent actual DialogueOwner uses native committed cut/epoch,
  existing preamble seal and exact frozen L ranges. Current successor
  reuses that seal and R, no facade JSON preamble or legacy digest.
  Source validation checks record-header facts as well as existing
  frozen-message proof. Native persisted dialogue and restart fixture:
  empty refusal, direct sealed-part identity, exact L/R separation,
  repeated capture, metadata-only change detected while the old
  frozen-message proof still matches, changed cut rejected.
- Seven focused dialogue pytest; seven CTest (relevant standalone table
  and checkpoint graph, prompt epoch, active restore and bootstrap).
  No new generated transitions or ABI layout. Actual compact execution
  and archive/install still uncomposed.
- Memcheck actual persisted dialogue with the new compact captures:
  31,077 allocations, 31,069 frees, 3,359,157 bytes allocated; zero
  definite/indirect/possible loss, zero errors, 2,548 bytes still
  reachable. Driver SHA256
  aba5b006beb098ccdd98340df5e810d55236954bd74ee1806a66882c9edb4511.

### 2026-12-07 — Native compact archive staging (3a8c62d8)

- Actual independent MemoryCheckpoint on the existing FF archive lane;
  authenticated restored graph, current READY run and exact cut/source
  proof required. Archive reference and encrypted prepared batch authored
  by the existing redaction/calendar/outbox owners. Physical transport
  and durable outcome remain distinct; only committed successful outcome
  yields detached stage evidence. No new transition topology.
- Actual private persisted dialogue fixture rejects absent/running/wrong
  candidate, stale cut/pin and invalid timezone. Real filesystem
  obstruction fails with not-applied extent; explicit subsequent stage
  succeeds. Wrong/duplicate tickets and overlapping restore/save/
  stage/close refuse. Actual authenticated outbox contains the exact four
  visible user/reply rows, source stamp and operation; checkpoint sequence
  and history remain unchanged, calendar publication absent.
- 7 focused dialogue pytest, 8 CTest (Memory owner, bootstrap/config/
  checkpoint/restore, table/checkpoint graph, prompt epoch and active
  restore). Unsuppressed Memcheck actual persisted dialogue plus archive
  stage/refusal: 39,275 allocs, 39,259 frees, 5,953,311 bytes allocated,
  zero definite/indirect/possible loss/access errors, 3,660 reachable.
  Driver SHA256
  939324894aeccc14f5f183d4ec723030943e5ae0b4737de566319b1f314c8ca0.
  Staging is not installation or reconciliation, and no live activation.

### 2026-12-07 — Native text compact install and continuity (bd5b0768)

- Actual MemoryCheckpoint staged archive receipt retained by the owner;
  exact source, ready run, candidate digest and no-reference closed
  graph verified. Typed seed and unchanged R use the same Table
  compact publication implementation, generated cut/run commit and
  prepared metadata owner. In-memory and durable result distinct.
- Native ordinary Model/Prompt composition now includes the existing
  cached continuity seal (also switch advice). Actual post-compact
  restart initially omitted the summary, exposing the old Python
  contribution dependency. Rebuilt native integration sends summary
  exactly once, no old full text, and preserves selected endpoint/effort.
  The completion wire coalesces adjacent user messages; semantic L/R
  remain separate. Direct typed partial-cut table fixture retains R token.
- Private persisted dialogue supplies a validated text document directly,
  not a model compact generation: missing archive, malformed/changed
  candidate refusals; real durable install sequence 3; restored summary
  metadata and archive identity, compatible switch advice, third ordinary
  request and durable sequence 4. 9 pytest (7 dialogue + 2 Prompt/Model)
  and 9 CTest. No model image ABI or host SONAME changes.
- Actual TLC native compact run suite 4 safe models and 7 expected
  mutants. CompactInstallDurability composes generated run, table, cut
  and archive/journal slot relations, tests archive-before-install,
  exact-source, atomic memory publication, durable-after-install and
  storage exclusion. Mutants demonstrate missing stage/source/durable
  guards cause counterexamples. It does not prove runtime payload or
  physical I/O; actual private integration checks those separately.
- Unsuppressed Memcheck actual persisted compact/install/restart/resume:
  57,432 allocs, 57,416 frees, 7,626,918 bytes allocated; zero definite/
  indirect/possible loss or access errors, 3,788 reachable. Driver SHA256
  dcdad1477b6fb3ebbce76f8f97cc7256028262472d9882b61eb63979adc01240.
  Compact model dispatch, opaque window install, checkpoint failure
  orchestration and archive reconciliation remain separate gates.

### 2026-12-07 — Native checkpoint-bound archive reconciliation (c5accfa3)

- Joined native table/cut observation and authenticated journal head/
  shared directory fence through actual archive effects. Typed archive
  membership reuses per-record identities, not packed snapshot or
  compatibility JSON. Restored current-format baseline, stale head and
  busy lock refusal; no active compact run or legacy synthesized cut.
- Native current-only archive stage refuses unfinished/ambiguous old
  layouts, initializes strictly fresh marker atomically with no-replace
  publication/fsync, validates actual calendar-version staged record.
  Old facade archive operation remains distinct. Initial integrated test
  exposed missing marker -> old-format stage -> legacy reconciliation
  refusal; corrected current-only path, not a fallback.
- Actual private compact install checkpoint 3, real exclusive core lock
  obstruction, other writer advances checkpoint 4, stale head rejected
  with outbox intact, authenticated reread. Real calendar path obstruction
  retains archive, explicit subsequent reconciliation produces four
  exact unique daily rows and retires the outbox. Repeat unchanged bytes;
  actual native restored ordinary request/checkpoint 5.
- Independent 9 focused pytest, 9 CTest; rich 169 archive/calendar,
  checkpoint/lane/outbox/plan/range/frozen archive, portable transaction
  and mapped journal pytest, no skips; 4 selected CTest (archive outbox,
  journal, table and checkpoint graph). Actual rich binding rebuilt.
- Actual generated journal/slot verification and TLC 8 safe models,
  17 expected mutants. New ArchiveCheckpointFence composes generated
  slot with abstract exact-head lock; stale guard, writer-during-effect
  and effect-without-guard mutants rejected. Actual runtime lock and
  authentication checked independently. No new state machine topology.
- Unsuppressed Memcheck actual compact/archive/reconciliation/resume:
  69,959 allocs/69,943 frees, 9,588,013 bytes allocated; zero definite,
  indirect or possible loss, zero access errors, 3,788 bytes reachable.
  Independent driver SHA256
  b603cd9b4e812c74cf894b4bfe005e8fea27d012660af8ca450b12979bfd392d;
  rich extension
  99c7954c914181b2c0a25b59a65f2f3a8c93693450f8b2ccbc6fc76ba1309674.
  No live activation, model provider compaction and full graph still open.

### Semantic compact candidate generation

- Actual selected assembly catalogue publishes semantic/opaque strategy
  plus the visible-size estimate ceiling, under the committed binding.
  An independent pinned legacy model-adapter comparison verifies the
  selected mode (including nonnative Responses models).
- Native semantic projection uses frozen L and a one-message suffix;
  actual bound preparation/opening refuses wrong mode, a nonempty tool
  choice, and a substituted detached seal before submission. Actual
  completed text is physically closed before checkpoint validation.
- Private integration: two ordinary turns, an actual model-generated
  semantic candidate, durable compact installation, authenticated archive
  reconciliation, restart and a third ordinary turn. The fixture asserts
  wire prefix, one compact instruction, empty tool surface, selected
  credential and effort. This does not yet wire compact into the live
  DialogueOwner command lifecycle or implement opaque compact execution.
- Independent 11 pytest, 5 selected CTest; matching rich extension 402
  focused model-contract pytest, no skips. Host SONAME 136, IR 32,
  unchanged image ABI. Unsuppressed Memcheck: 74,571 allocs, 74,555 frees,
  10,314,940 allocated bytes; zero definite/indirect/possible losses
  and memory-access errors, 3,788 reachable bytes.
- Independent driver SHA256
  b0a0bf54739e4666bbd31c16a5d2fb95a3bc0fb00f96f9a73ff77542b5c5880e;
  rich extension SHA256
  944de703d7721c285feb1af46e9f558bb8838d28428f46cc68bb9795ab8441f7.
  No new generated topology or production activation.

### Explicit native dialogue compact and crash-left archive recovery

- The actual exception-disabled standalone DialogueOwner and its
  `pal-native dialogue` libuv consumer compose selected assembly binding,
  sealed semantic preparation, one model round and physical join,
  candidate validation, archive stage, in-memory installation, durable
  checkpoint and authenticated reconciliation. Exact outer/inner
  ticket checks remain enforced. Only human text/control enters this
  independent composition; no implicit generation/retry or tool execution.
- The generated DialoguePhase relation now includes compact phase
  exclusivity and authenticated startup reconciliation. Pinned
  `check_dialogue.py` verified generated-relation conformance and ran
  actual TLC: 5 safe models and 18 expected counterexamples. New guard
  mutants cover wrong compact/restore receipt, archive before join,
  install without stage, reconciliation without durable save, premature
  Ready, legacy archive admission, and skipping current restore recovery.
- Actual standalone private provider integration rejects empty compact,
  rejects an invalid candidate without installing, then performs two
  successful semantic compacts across three processes. Summary-only
  compact refuses without submission. The original and replacement
  continuity each occur once; daily archive has four distinct message
  IDs with no duplicate retired history. Actual native owner fixture
  injects calendar obstruction at admitted save, proves durable checkpoint
  with incomplete reconciliation, startup refusal with retained outbox,
  exact startup reconciliation after obstruction removal, two unique
  archived messages and resumed dialogue. Incomplete reconciliation is
  tested by its actual stage, not solely its low-level receipt code.
- Independent Release build with APP/LIVE disabled: 13 focused pytest
  (no skips), 6 CTest. Final CLI test rerun 2/2 after move-only cleanup.
  Host SONAME 136 and IR 32 unchanged; no linked libpython.
- Unsuppressed Memcheck on the exact final CLI across three processes
  (20,240 / 24,273 / 19,925 allocs) and the actual owner
  archive-failure/recovery fixture (33,280 allocs): all zero definite,
  indirect or possible lost bytes and zero access errors; 2,676–3,532
  reachable bytes per process. Final CLI SHA256
  238118807cf2c631879b0eab35680f551fb0b6f7308e9fa6161625250d4bdb5b;
  driver SHA256
  e1de4721561204be331b5d906380572ae80920ff3cbf314e393b3381a2227503.
  This acceptance is not opaque-window execution, full production
  graph acceptance, or production activation.

### Catalogue-bound native opaque compact model program

- Model host SONAME 137; image ABI 93/IR 32 unchanged. The native
  async operation uses the existing CompactAdmission/physical carrier
  program. Actual selected binding supplies mount, origin and
  configuration-derived native adapter identity; the attempt retains
  its original measured L seal and rechecks current binding on every
  drive. No new state-machine topology or Python runtime input.
- Independent actual model-port fixture (synthetic bound loopback
  declaration, real Responses shape/default assembly/common strategy):
  count/compact/successor-count all physically joined, exact returned
  output and bound marker, no tools. Wrong mode, source/tool surface,
  substituted projection and simultaneously substituted seed+projection,
  auxiliary-as-generation and premature advance refuse. Source count,
  provider 429, unsolicited historical tool output and successor count
  failure all have exact joined terminal/finish behavior. No provider
  request after early refusals; no retry of submitted compact. Cold
  persisted official-route strategy is separately checked against the
  pinned legacy oracle. Native Unicode 15.1 Nd table (680 code points)
  compared against every Unicode scalar in the pinned interpreter.
- Independent focused pytest 26/26 and selected CTest 6/6. Rebuilt
  matching rich extension 408 focused model-contract pytest plus all
  16 existing catalogue/portable compact differential and failure cases;
  no skips in the selected sets. Actual generated compact admission
  relation conformance and the compact block of the pinned
  `check_model_registry.py`: 5 safe TLC models, 18 expected mutants.
- Unsuppressed Memcheck of success, invalid returned historical
  tool output and successor count refusal: 10,331 / 7,432 / 10,207
  allocations; zero definite/indirect/possible loss and zero access
  errors, 528 reachable bytes per process.
- Independent driver SHA256
  84fe817d5759efb01b717e8f94f0060b02a5557cbb33dda91ccd90715c08b7c0;
  rich extension SHA256
  a4fea7c270d9489df0d1d73af8bf786635c240b8438df24c257e97e4c62d321a.
  Native opaque Memory installation and full resident external admission
  remain outstanding. No production activation.

### Actual standalone opaque Compact, installation and restart

- Native Dialogue now consumes both committed compact modes. The
  opaque branch uses the actual async model attempt/physical receipts,
  retires the attempt before candidate publication, and records explicit
  finish disposition on failure. Exact cached source count can settle
  without a new carrier. The generated consumer relation separates
  driving/observing/joining/failure settlement from archive publication.
- Common Memory installation handles distinct semantic text and opaque
  candidate values under one READY cut/staged archive/checkpoint protocol.
  Model-owned materialization transfers detached Replay IR; Memory
  recomputes its full route/marker/output digest, checks native marker
  identity and bound count, and rejects tampered or cross-kind candidate
  substitution before table/cut mutation. No new host/image ABI.
- Actual private `pal-native dialogue` with test-only loopback assembly
  and real Responses shape/access/common strategy: two opaque compacts,
  three separate processes, HTTP 429 and successor-count refusal paths,
  exact source-count reuse following explicit retry after 429, joined
  failure with unchanged checkpoint, no automatic resubmission. Both
  old and replacement opaque replay occur once at the correct boundary;
  exactly four distinct original daily message IDs archived. Cross-shape
  read-only advice correctly requires handoff/compact without target
  submission; actual think high persists through further compaction and
  restart. Existing semantic archive obstruction and startup recovery
  fixture still passes.
- Independent 15 focused pytest, 6 selected CTest, no skips. Actual
  generated DialoguePhase relation conformance and pinned TLC 6 safe
  models, 23 expected mutants (new exact ticket, live carrier advance,
  archive before final, early Ready, repeated submission). Abstract
  count effects may settle by exact cached evidence; provider admission
  has its separately verified generated machine.
- Final independent exception-disabled binaries, APP/LIVE off, model
  host 137 and IR 32, no linked libpython. Unsuppressed Memcheck of
  final opaque/control fixtures (six processes) and actual semantic
  owner archive failure/recovery: zero definite, indirect or possible
  lost bytes and zero access errors, approximately 2.7–3.6 KiB
  reachable per process. Hashes: CLI
  5f059aa6d82f5a5db04f3ed5631d8be85aacbd5af8983ef7ef227deaa0e96416;
  dialogue driver
  ac2a9024ec4066dac8d5f6315e3d53fbd27e05a0f33569142e60a41001afaae4;
  private test-only assembly
  650b770e33b0ff8d13c7be148e1498ae66f2f8e948bf2c643dba81a857fc9675.
  Portable cross-shape handoff and full production native owner graph
  remain separate unclosed gates. No production activation.

### Explicit incompatible model handoff (host SO 138)

- Human advice/confirmation now distinguishes direct selection and
  portable compact-required selection. Actual durable source settings
  must match the original advice before model submission. A semantic
  request on an otherwise opaque-mode source retains the exact source
  seal and target catalogue binding/budget; host preparation and bound
  generation revalidate the target. The portable history installation,
  archive reconciliation and post-commit fresh target assessment
  precede the original native selection CAS. Shape/image ABI unchanged.
- Independent loopback Responses-to-Completion CLI fixtures cover
  summary-only restored opaque history, source provider 429 (no retry
  unless explicitly confirmed again), and an external settings edit
  after submission (no overwrite, committed checkpoint retained).
  Target wire includes portable continuity once and no source opaque
  replay; actual target generation and restart both work. No duplicate
  archived original messages. No official-provider or production run.
- Focused independent exception-disabled Release: 18 pytest, 6 CTest.
  Generated relation conformance and actual pinned TLC: 7 safe models,
  28 expected counterexamples (5 new explicit handoff guard mutants).
  Rich checked edge rebuilt: 408 focused model tests and 16 pinned
  portable-compaction differential cases, no skips.
- Unsuppressed Valgrind Memcheck of 13 actual CLI processes spanning
  those three handoff scenarios: zero definite, indirect or possible
  lost bytes and zero access errors. Final independent CLI dynamically
  loads model host 138 and IR 32, no libpython. CLI SHA256
  1ea0f7e2622cb1912b5cc431f5e9a7fbf503b0062042451e91f63b03173974ae;
  native dialogue driver SHA256
  6168dca6d633ba644e5afc3d52b60ff19494ad5cc6779b8b81f45cd88c1c395f.
  This verifies the explicit ordinary-human handoff; the complete
  production graph and final release gates are still unclosed.

### Native persisted Identity and shared cold prompt renderer

- Independent v2 dialogue manifest omits the system literal and reads
  the existing native identity storage/projection. Warm L1 owns the
  frozen preamble; the replacement profile is detached until a joined
  successful Compact. Ordinary warm turns perform no identity DB
  reads or fixed-body copies. Compatible model controls do not require
  a pending profile read. Confirmed handoff keeps the old source seal
  and evaluates the prospective fixed body against the actual target
  after the durable compact; oversize target refuses the selection.
- Exact cold read-only renderer vs committed PromptPlan message records
  compared by the native prompt driver (including IDs). Profile fixture
  exercises malformed startup, changed persisted profile, failed compact,
  continued old preamble, successful semantic compact/new preamble,
  restart, compatible direct switch with malformed pending profile and
  refused explicit refresh. Cross-shape fixture exercises successful
  portable profile handoff and target fixed-budget overflow. Actual
  opaque replay suppression of plaintext fixed instructions is retained;
  same-opaque-window persona refresh remains unverified.
- Independent exception-disabled Release: 21 focused pytest, 6 CTest.
  Rich edge identity repository/projection and prompt-layout regressions:
  60 pytest and 2 CTest. No skipped selected tests. Generated
  DialoguePhase conformance and pinned TLC rerun: 7 safe models and 28
  expected mutant counterexamples. No new machine topology.
- Unsuppressed Memcheck: 8 actual separate CLI processes, zero
  definite, indirect or possible lost bytes; zero memory access errors.
  CLI SHA256
  197b1d58e876a29d561d37acd25038845a95c9aa82600b26d375d87139ca8aa3;
  prompt model driver SHA256
  5cd0a8939998b6a5eaa5f2e36558a5103ed910e70456014e18999c1c0eeaa548;
  dialogue driver SHA256
  f1c25193550d52ac027e6b63de67d4fe5fdbedf3ca6df0cf83c2bb7375ca1f85.
  Host/image/IR ABI unchanged. Identity DB reads are synchronous
  cold/control operations in this private CLI; no production graph,
  channel integration or release acceptance is inferred.

### Exact fixed successor for native opaque Compact (host SO 139)

- Bound no-pending-R opaque Compact now retains the exact detached
  prospective fixed input in preparation/seed/attempt and verifies
  both source and successor identities. Source uses the old committed
  preamble. Successor verification splices the new opaque marker
  onto the retained prospective fixed range; shape encoding suppresses
  only unchanged covered fixed items. No handwritten phase or change
  to the shape/image/IR ABI. Bound attempts refuse legacy public manual
  begin and direct effects from preparation, including before startup.
- Actual model host fixture: missing/nonfixed successor refused;
  same-content independently sealed successor and replaced source
  refused; changed fixed body appears in the successor count while
  unchanged fixed body is suppressed. Existing explicit settlement
  and refusal paths retained.
- Actual independent v2 CLI loopback fixture: a persisted persona
  change while the old epoch is fixed, opaque Compact with changed
  successor, explicit successor-count refusal and retry. The verified
  successor input exactly equals the next actual generation prefix
  after restart (with unchanged persisted profile data); old prefix
  remains after failed compaction and no original daily message ID
  is duplicated. Durable retention of the accepted prospective
  preamble against an intervening profile edit is a separate gate.
- Final independent exception-disabled Release: 23 dialogue/prompt/
  policy pytest, 6 bound opaque model-host pytest, 6 CTest. Rich
  rebuilt ABI 139 edge: 409 focused model pytest and 16 pinned
  portable legacy compaction differential cases. No skips.
- Generated DialoguePhase and CompactAdmissionPhase relation
  conformance, pinned actual TLC: 13 safe models, 32 expected mutants.
  The new abstract fixed-successor model checks exact start, build,
  joined count identity and publication after count; C++ fixtures
  verify real typed pin/receipt guards.
- Unsuppressed Memcheck 4 actual CLI processes and 3 model-host driver
  processes: zero definite, indirect or possible lost bytes, zero
  memory access errors. Independent CLI links host 139, IR 32 and
  no libpython. SHA256 CLI
  e51986e5de12215eba74c0ea073593cf48901c6749225c650fbfcb8bf822e442;
  model host driver
  5d261942bff28a91a9697bb5217c0cd49991b8c0b69f2b7b1731afc94a386ea6;
  dialogue driver
  389da600bb71aaf256b585339907659864c474d9ebdc07cf50d79308fd588586.
  No production activation or full production graph acceptance.

### Durable next-epoch preamble in native compact publication

- Native Prompt constructs fixed messages for the actual next committed
  cut generation and obtains initial instruction baseline from the
  existing History planner. The staged archive receipt retains that
  candidate, independently of the old source. Native History installs
  it in the existing summary prompt-context record, with the table/cut/
  ledger and authenticated checkpoint. No host/image/IR ABI or storage
  schema revision, no new runtime phase. Returned archive receipt
  mutation cannot replace the owner's candidate.
- Actual native driver compares exact successor message records and
  the initial-source baseline to normal cold PromptPlan, refuses a
  wrong successor epoch before archive effect, validates staged receipt
  isolation, and verifies the committed pin/ledger after authenticated
  restore and subsequent ordinary generation. Existing archive
  obstruction and stale-head checks retained.
- Actual private v2 CLI tests semantic, opaque and portable handoff
  compact; valid or malformed persona DB edits after successful
  compact but before first next-epoch generation/restart do not thaw
  the preamble. Failed compact retains old epoch; opaque verified
  successor count input equals next actual shape input prefix.
  Warm restore skips the profile-body read; temporary cold author
  copies are retired after publication. Direct compatible controls
  keep the committed pin even when pending identity is invalid.
- Final independent exception-disabled Release: 23 focused pytest,
  8 CTest. Rebuilt rich edge history/restore/checkpoint/prompt/archives:
  283 focused pytest and 3 CTest, no skips. Generated Dialogue and
  CompactAdmission phase conformance and pinned TLC: 14 safe models,
  37 expected mutants (including the new staged/installed/restore/
  generation fixed-identity and unjoined-save guard checks).
- Unsuppressed Valgrind Memcheck of the final CLI profile fixtures and
  persisted native storage driver: zero definite, indirect, possible
  lost bytes and zero memory access errors. CLI links host 139, IR 32,
  no libpython. Final SHA256 CLI
  1513ddfe57e379b4363884a7658e107bc20f5c623d34645c2713a659c914b7c7;
  dialogue driver
  acd6af8883adcfaf5197e1cd5f2d9614c8d78deb8d1a56df493c38a4143d00f1;
  prompt driver
  a9e25ac491910a1b4f64f9e376429761d390c705645c641dab04f36aabca2798.
  No full production graph acceptance or live activation.

### Persistent independent native ingress loop

- The ordinary human stdin adapter now has one bounded resident-affine
  input mailbox on the same libuv loop that watches actual native
  receipt fds. Input callbacks only collect bytes; one-line FIFO
  consumption/classification remains outside the callbacks and behind
  the existing business receipt join. No new tool or autonomous input
  surface. No host/image/IR ABI change.
- Actual delayed loopback provider fixture fills the mailbox beyond
  the OS pipe capacity before releasing the first request, observes
  finite backpressure, and verifies no overlap, FIFO reply/control
  behavior and exact checkpoint sequence. Real regular file input
  exercises UTF-8 split over an 8 KiB read boundary, EOF without newline
  and early file-close settlement. Real pseudo-TTY fixture verifies
  original descriptor status flag restoration, and malformed UTF-8,
  NUL, over-limit input and empty /dev/null paths retain their
  refusal/closure semantics.
- Final independent exception-disabled Release: 24 focused pytest,
  8 CTest, no skips. Actual generated DialogueIngressPhase conformance
  plus existing Dialogue and CompactAdmission relations, pinned TLC:
  16 safe models and 41 expected mutants. New ingress safety model
  covers bounded FIFO, full-buffer resume, exclusive business consumer
  and physical join; 270 distinct states. It abstracts the byte framing
  and actual libuv effects, covered by the physical executable fixtures.
- Unsuppressed Valgrind Memcheck of 14 actual CLI processes (pipe, TTY,
  file/early exit, malformed input, semantic and opaque compact/restart):
  zero definite, indirect or possible lost bytes and zero memory
  access errors. Final CLI SHA256
  9f471fb55b53a0e145ee69332ba327b77843b2636fde0de7571803c9bf121f69,
  links host 139, IR 32 and no libpython. This is independent local
  ingress acceptance, not production Channel Hub/MPSC or full native
  graph acceptance. No live activation.

### Typed independent human dialogue session

- The independent native session owns manual control routing, the
  one-use confirmation ticket, identity and typed receipt joins.
  Both the CLI and the direct native fixture link the same
  exception-disabled library. Input/output presentation remains
  outside the session. Literal slash-looking assistant output stays
  ordinary text, not a control invocation.
- Final focused independent suite: 26 pytest, 8 CTest; existing rich
  control boundary regression: 56 pytest. Generated HumanSessionPhase
  conformance and pinned TLC: 18 safe models, 46 expected mutant
  counterexamples across the dialogue/compact/ingress/session suite.
- Unsuppressed Memcheck: 5 focused tests, 10 actual processes, zero
  definite, indirect or possible lost bytes and zero memory access
  errors. Final independent CLI SHA256
  cddd101e693dd979cb4a416c8235d4ece3353fea56200c04d90a94e0a337462d,
  direct driver SHA256
  0573ae8c9c665fde095ef49407caa3bab5c04f28f52ca399e083e8785019eb6f.
  Host ABI 139 and IR ABI 32 unchanged; no libpython dependency.
- This verifies the independent ordinary human session, not production
  channel composition or full native cutover. No live activation.

### Typed cold dialogue configuration admission

- Immutable native configuration receipt checks load and parse evidence,
  numeric ranges and conversion to integer milliseconds for both ordinary
  and Compact deadlines. The actual CLI rejects invalid configuration
  before model or durable-storage startup. The private CLI fixture checks
  zero provider submissions and byte-identical runtime-root files after
  a refused zero Compact deadline, then continues normal dialogue.
- Actual independent exception-disabled Release: 22 dialogue pytest and
  11 focused CTest passed. The configuration driver covers missing
  defaults, retained immutable evidence, malformed/field diagnostics,
  each scalar refusal, millisecond boundary and zero recovery/margin.
  A broader preliminary CTest selection included three unbuilt drivers
  (identity projection, memory metadata, resident noexcept); these were
  not run and are not part of the 11 reported passes. No new transition
  topology; existing generated relations unchanged.
- Unsuppressed Memcheck: configuration driver plus seven CLI processes,
  zero definite, indirect or possible lost bytes and zero memory access
  errors. CLI SHA256
  0ee8d889dd00596675bc86fd00ebb62ef10244017f4f2ab14490b35e4b77389c.
  No live activation or full production acceptance.

### Independent ordinary-human host composition

- The CLI and direct native driver now link the same startup composition.
  The direct fixture verifies missing deployment and late missing-image
  refusal with cleanup receipts, contention on the actual root lock,
  foreign-thread and reentrant close/input refusal, two actual local
  provider responses and the authenticated recovered checkpoint after
  closing/reopening the same root. No tool surface. The generated
  DialoguePhase/HumanSessionPhase relations are unchanged.
- Final exception-disabled independent Release: 23 dialogue pytest,
  11 focused CTest; unsuppressed Memcheck on the actual direct host
  fixture and CLI failure/startup/recovery paths: 2 pytest, 8 processes,
  zero definite, indirect or possible lost bytes and zero memory
  access errors. CLI SHA256
  4a49cbde28edf604531c2963279d5ebacd26adea9abc0a9e0ae309c0ba9895b2,
  direct driver SHA256
  be8a3d029e45158025ddd353917f6357357cd80bf0c2c68599c66d7e944776a1.
  Host ABI 139 and IR ABI 32; no libpython. Independent host only,
  no production graph acceptance or live activation.

### Explicit isolated NativeBootstrap installation

- Actual rich exception-disabled build aggregate target
  `pal-native-bundle` completed. Private CMake component install and
  relocation test passed. Separately rebuilt the diagnostic-only
  profile and passed all three bootstrap config/checkpoint/bundle
  CTests. No interpreter is needed at runtime.
- Relocated the full artifact to a private directory whose name
  contains a space; disallowed loader overrides. The installed CLI
  RUNPATH is `$ORIGIN/../lib/pal-native`; ldd resolved host ABI 139
  and IR ABI 32 exclusively from that relocated artifact. All nine
  installed images were byte-identical to the actual built images;
  their loaded native IR dependencies resolve from the same installed
  directory. No missing dependencies or libpython.
- Actual installed Linux CLI: 5 loopback pytest fixtures passed
  (ordinary history/recovery, explicit Compact, persisted identity,
  bounded ingress, and manual model/effort control). The installed
  ordinary manual-control fixture also passed unsuppressed Memcheck,
  zero definite/indirect/possible lost bytes and zero access errors.
  Size of staged rich artifact: 17 MiB (including all images,
  excluding system libraries). Installed CLI SHA256
  e70d7789eb58f551ac0ed150aaf54ca74b4e23e7eb4723c6418ebf780335125f;
  Model Host SHA256
  4bc18732c4bb0aae7e86f39a587b29f153b8438b8a266e0eb0dde955fde4868e;
  IR SHA256
  2a9cadafdc8ba61da5fda440b9d65b68d502cd8a9176ea598e0254de9c290a9c.
  macOS relocation is not verified on this Linux host. This is an
  independently installable ordinary-dialogue artifact, not full
  production graph acceptance or runtime activation.

### Actual separately pinned legacy ordinary-dialogue comparison

- `test_native_dialogue_legacy_oracle.py` launches the actual legacy
  Python socket runtime from clean source revision
  278746586f47da59a16db6e36b60e8378a3792bf; the runner also asserts
  that its imported Pal source is within that checkout. The independent
  native CLI is the host ABI 139 / IR ABI 32 candidate. Both use private
  roots with a detached identical initial SQLite configuration and a
  synthetic local completion provider. No real provider or credentials.
- Final focused verification: 1 passed (no skip), two legacy runtime
  processes and two native host processes. First and second ordinary
  human replies, explicit `/think high` without provider submission,
  normal shutdown and third ordinary reply after reopening. Both
  dispatch precisely three actual requests, with identical ordered
  exact human/assistant text parts; both persist the selected endpoint
  and high effort. Native restore sequence is 2; the legacy runtime
  reports actual L1 checkpoint save at each shutdown.
- Intentional scope difference: legacy sends its fixed tool declarations
  despite the fixture endpoint declaring no tool support; native
  ordinary-dialogue composition does not expose tools. The provider
  returns only text. No tool behavior, whole prompt byte parity,
  full production service equivalence or latency/RSS comparison claimed.
  No runtime activation.

### Independent legacy model-control and portable compact handoff

- Extended the pinned full legacy socket / actual native CLI oracle to
  three focused cases. Same-model endpoint alias uses the legacy panel
  revision and native explicit advice/confirm during a live process;
  observed original active selection and effort before confirm,
  three ordinary submissions on each implementation. Distinct model
  IDs under the same completion shape require Compact after history;
  observed legacy confirm/think panel sequence and native compact
  advice/confirm, exactly four provider requests on each:
  source generation, source Compact, target generation, target
  generation after restart. Native successful selection receipt
  proves compact checkpoint 2; restart restores sequence 3.
- All three cases passed, no skips. Advice-only and compatible
  selection do not submit to the provider. Actual provider wire
  confirms correct model IDs and unchanged user/assistant text in
  ordinary generation; after handoff the accepted same continuity
  summary replaces the discarded first exchange. Both independently
  persist active endpoint and selected effort. The distinct-model
  compact comparison covers the common local semantic contract, not
  full compact prompt byte identity or cross-shape/opaque parity.
  No tool calls or live activation.

### Actual cross-shape legacy/native ordinary handoff comparison

- Pinned independent legacy runtime versus native host ABI 139 / IR 32:
  six actual ordinary-control scenarios passed, including all three
  Completion-to-Responses/Anthropic/Gemini-full transitions. Each
  cross-shape scenario has exactly four generations on both cores,
  zero read-only provider count requests, and the native actual
  SQLite observation before confirmation proves no selection change.
  Actual endpoint paths, distinct model ID, exact authored text
  parts, summary publication, discarded old source and durable
  selection/effort all agree through restart.
- Rebuilt actual shape image offline driver and ran official-SDK,
  independent wire-recording and actual four DSO stream corpus
  regressions: 401 passed, no skips. These decode recorded values
  without executing tool calls.
- Unsuppressed Memcheck on the actual native three cross-shape
  scenarios: 3 pytest, 6 native processes (handoff and restart),
  zero definite/indirect/possible lost bytes, zero access errors.
  No production activation. Gemini fixture selects full history,
  not the stateful parent-book assembly; no claim of complete
  stateful/opaque provider strategy or production tool parity.

### Native exact complete-module checkpoint storage

- The actual exception-disabled MemoryCheckpoint writer now accepts an
  exact current descriptor inventory containing Memory schema 6. Other
  owners contribute detached packed module objects; the Memory writer
  contributes its own current history and metadata. The private real
  driver refuses missing, duplicate, foreign, wrong-current-schema,
  empty and Memory-override values without submitting any FF operation.
  It also refuses an unknown current Memory schema before opening a
  journal. Correct module-set order is irrelevant to no-op detection.
- Actual encrypted full/delta saves and reads: sequence 1 complete
  snapshot; sequence 1 no-op with reordered contributions; sequence 2
  changed passive module only; malformed packed module object produces
  not-applied receipt and fences observation; authenticated recovery
  still has sequence 2 and both passive module values; omitted
  contributions after restore refuse; combined history/module update
  commits sequence 3 and is recovered by a separate native reader.
  Wrong expected module graph cannot recover that checkpoint. Existing
  result-reference retention refusal is unchanged.
- Final independent Release: 13 selected CTest and 29 dialogue/actual
  legacy-oracle pytest passed, no skips. Existing generated journal and
  snapshot-transaction relation conformance with pinned TLC: 10 safe
  models, 19 expected counterexamples. No new transition topology.
- Unsuppressed Memcheck of actual multi-module driver: zero definite,
  indirect or possible lost bytes, zero access errors (200 bytes still
  reachable). Final CLI SHA256
  901f88b454f2616c21b8c29878db4a8008d5918c29b5c3069929f840785fa560;
  multi-module driver SHA256
  45f738707405f545b79a6b0af895e8e9fd70ed16124af5498aac9d0b9f2967ad.
  This is native storage admission and durable recovery, not proof that
  every production module owner has been captured or installed. No
  production activation.

### Native passive Checklist owner and durable snapshot

- Built the actual exception-disabled native Checklist owner and
  linked it into the existing native Memory checkpoint driver.
  Direct fixture covers Unicode whitespace/code-point bounds,
  duplicate and invalid status refusal, exact mark/idempotence,
  complete-and-clear, prepared restore, moved-from prepared refusal,
  wrong-thread read refusal and malformed plan preserving live state.
  Independent clean pinned legacy owner snapshot comparison passed.
- The actual multi-module journal fixture now captures native
  Checklist state alongside Memory and a passive profile contribution.
  On authenticated recovery installs an actual prepared Checklist,
  changes one item, commits together with the next History delta and
  observes the completed item in a separate cold read. The previous
  strict module-set and corrupt-payload refusals remain tested.
- Final focused independent build: 4 CTest, 15 pytest (one actual
  legacy/native checklist oracle plus existing Python checkpoint
  recovery regressions) all passed. Unsuppressed Memcheck on the
  actual value and multi-module drivers: zero definite, indirect
  or possible lost bytes and zero memory access errors. No new
  transition topology or live activation. The production Python
  Checklist facade is not yet bound to this new owner.

### Native Checklist Portal facade and selection

- Actual rich Portal extension built with the existing isolated source
  overlay excluding the unrelated incomplete File async edge. Host
  ABI 139 / IR 32. Native facade has only its owning Portal object;
  existing plugin creation selects its factory once. The actual
  existing module registration, checkpoint-state port prepare/reset/
  install, Unicode/value comparison, cross-Python-worker calls and
  one-use capsule rejection passed. No change to tool capabilities.
- 52 focused pytest passed against the actual rich extension,
  including existing Checklist and checkpoint recovery regressions.
  Independent native build: 3 CTest and 1 pinned legacy oracle passed.
  Standalone Checklist value driver Memcheck clean. The ordinary
  Python portable suite separately passed 49 tests.
- Unsuppressed Python allocator Memcheck (PYTHONMALLOC=malloc)
  cannot claim whole-process zero leaks. Actual facade exercise
  reported 1,313,196 definitely lost bytes / 22,602 blocks; the
  same extension and facade import-only baseline independently
  reported 1,313,392 / 22,605. Direct extension import-only baseline
  reported 174,470 definite bytes / 3,168 blocks and 432 possible
  bytes / 6 blocks. Direct native Portal exercise with 20 and 200
  complete create/replace/prepare/install/stale-token/destroy cycles
  both reported exactly 174,611 definite bytes / 3,171 blocks and
  432 possible bytes / 6 blocks. Stack comparison puts the fixed
  delta in CPython allocations, no growth over 10x operation count.
  These baseline losses are not suppressed or counted as a full
  process pass.
- Domain/port static tests: 13 passed; the remaining import-cycle
  check failed on the existing file_edit / native_file_text /
  native_logical_state / native_file_async cycle. Independently
  reproduced the same cycle against a clean archived parent source.
  Full production build/graph and release gates remain open.

### Complete-module Compact publication barrier

- Fixed semantic and opaque Compact's shared native install path to
  prepare the exact complete current module set before table/cut
  publication. The same typed prepared values are consumed by the
  durable save. Individual malformed packed module objects and
  missing/foreign/wrong-schema contributions refuse before mutation;
  physical journal failure still uses the existing fencing contract.
- Actual multi-module encrypted journal driver stages a real native
  archive, rejects missing and malformed module contributions with
  no ticket, unchanged cut/history/READY run and sequence 3, then
  installs with the actual completed/cleared native Checklist and
  new passive profile. Exact save and archive reconciliation join
  sequence 4; independent cold recovery sees the compact seed,
  updated metadata epoch and cleared Checklist. No fabricated
  successful receipts.
- Final independent exception-disabled build: 14 focused CTest and
  29 actual dialogue/legacy-oracle pytest passed. Full pinned
  dialogue generated-relation checker: 18 safe models and 47
  expected counterexamples, including new InstallAfterModules
  mutant. This is abstract guard evidence, not arbitrary payload
  validation proof. Unsuppressed Memcheck of actual multi-module
  compact driver found zero definite, indirect or possible losses
  and zero memory access errors. No live activation.
