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
