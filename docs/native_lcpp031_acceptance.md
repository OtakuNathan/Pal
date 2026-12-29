# Limited C++ through LCPP031 on the Pal resident

**Local acceptance, 2026-12-29.** The comparison covers the original
`c0d02e2b0`, the migration at `6a578f87f` and the checkpoint optimization
at `f2f68abc8` on `experiment/limited-cpp`. All runs used private roots.
The host service and its installed packages were left untouched.

**Result.** The 118 production commands retained their original compile
guards and passed strict compilation. The local model requests matched
after normalizing temporary paths. Rebuild the complete image set for
any future rollout because the binary interfaces changed.

The ordinary build added 5.49% to total executable code compared
with the original release. Relative to the migration, [bounded reservation
during checkpoint decoding](#follow-up-on-branch-prediction) saved about
6.7% of resident cycles in 80-turn sessions. The loopback p50 fell from
3.355 to 3.113 ms for text and from 5.962 to 5.588 ms with a file read.
Use the ordinary build for shipping performance measurements. The strict
SDK emits extra diagnostics with this project's Lease checks enabled.

## Review map

| Boundary | Change | What to verify |
| --- | --- | --- |
| [Model service](../src/include/pal_native/model_service.hpp) | The same [Portal contract](../src/include/pal_native/model_service.def) generates typed calls and the operation table. An owning box binds a concrete implementation once. | Signature checking happens at binding. Destruction uses the creating image. Keep its generation pinned until callbacks and cleanup finish. |
| [Model host](../src/model/host_lane.hpp) | `HostStreams::prepare` went from 17 arguments to three. Its opening value is constrained to generation, auxiliary, recovery-count or heartbeat data. `open_generation` went from 16 to five. | A heartbeat cannot carry generation recovery state. Submission, settlement and owner lifetimes remain distinct. |
| [JSON](../src/include/pal_native/json_tokens.hpp) | `JsonTokenSink` is a concept. The consumer is statically bound. [Lexical code](../src/ir/json_scanner.cpp) for strings, escapes, UTF-8, numbers and batch classification is shared. | Check typed sink refusals, malformed input and token output against the reference scanner. |
| [Channels](../src/bootstrap/channel_capabilities.hpp) | A generation negotiates nine features as one `uint64_t` mask. The local and queued providers share checked operations. | Capabilities do not imply current readiness or delivery. Preserve the final receipt through queue backpressure and provider retirement. |
| [Execution](../src/bootstrap/tool_facet.hpp) and [dialogue](../src/bootstrap/dialogue_effects.hpp) | Typed delivery operations, owner-bound Lease access, FF continuations and single-use callback credits replace virtual forwarding and implicit captures. | Check cancellation, inline completion, duplicate completion and reentrant delivery. |
| [History](../src/history/checkpoint_msgpack.hpp) | A bounded writer encodes checkpoint payloads and the reader reserves space for small frames. | Check the encoded bytes and recovery against the previous representation, including rejection paths. |

### Binary compatibility

Rebuild the complete image set together. Model service revision 109 became
110, model host SONAME 177 became 178, IR SONAME 37 became 38, physical
language ABI 80 became 86 and Dreaming entry v4 became v5. Both mixed
Dreaming pairs were rejected. Matching configuration or RPC names alone
cannot establish C++ layout compatibility. A rollback needs the complete
matching bundle.

### Scope of trust

[Target-specific grants](../src/CMakeLists.txt) cover the native ABI calls
that cannot expose a typed interface directly. The [audit](../scripts/native/check_limited_cpp.py)
checks both granted directories and their contents. A new sibling file,
redirected header or broader trusted directory fails review.

| Trusted files under `src/` | Responsibility |
| --- | --- |
| `include/pal_native/interop/posix/open/{file,flags,pidfd}.hpp` | Fixed-signature open, descriptor options and process descriptor operations |
| `include/pal_native/interop/posix/{loader/credit,process/child}.hpp` | Dynamic loader credit, typed symbol lookup and OS process union fields |
| `include/pal_native/interop/uv/{thread/start,walk/handles}.hpp` | Pair C callbacks with their typed receiver at the call site |
| `include/pal_native/interop/{sqlite/config/options,ff/cancel/control}.hpp` | Fixed SQLite options and the FF cancellation ABI |
| `transport/abi/curl/handles.hpp` | Own typed easy and multi handles, bind option types, receivers and completion data |
| `live/abi/cpython/descriptor.hpp` | CPython's writable method and module descriptors |

Two additional grants apply to test adapters only, for pthread entry and
SQLite fault injection. Allocation, construction and reinterpretation grants
are separate from trust. The plugin still checks the business callers.
The audit preserves the `src` and `tests` roots, SDK warning flags, exception
mode, target multiplicity and Lease configuration. The SDK is
`limited_cpp@2d81722`, including the dependent-call fix in `cd1c930`.
A Clang diagnostic verifier checks positive and negative probes before
compilation. All 11 SDK tests passed.

## Verification

| Check | Result |
| --- | --- |
| Production with Clang 19 and Limited C++ | 118/118 Pal compile commands matched the baseline and passed. The strict graph also builds 10 external CCTZ units and two Limited C++ plugin units. |
| Strict fixtures | 52 changed test translation units, 54 compile commands in 53 fixture targets, plus six additional dependency commands. The combined build covered 178 distinct Pal commands. Both the standalone audit and the linked Ninja build covered the entire selection. |
| Ten-parameter limit | 315/315 ordinary commands across `all` and 178/178 strict commands including the WebSocket phase driver. |
| CTest | Ordinary 164/164. Strict selected 44/44. The final WebSocket phase fixture also passed separately in ordinary and sanitizer builds, covering 95 combinations of phase, event and upgrade evidence. |
| Transport | 77/77 on each of the ordinary and strict HTTP and WebSocket driver sets, including bridge, resident and phase cases. The persistence and HTTP recovery selection passed all 76 cases. |
| Python | 15,070 passed and 33 skipped in four batches. The updated checker and fixture-script selection passed 14 focused tests. |
| Contracts | Mypy passed 155 files. All 23 architecture checks, the scheduling check and the model inventory passed. |

The four batches passed 4,948 / 4,814 / 2,601 / 2,707 tests in `core-a`,
`core-b`, `bunshin-a` and `bunshin-b` order. Their 33 skips include
six real-provider cases and ten inapplicable shape or owner combinations.
The three opt-in dialogue benchmarks passed separately on the final build.
The other 14 use the historical demo and are described below. The batch
totals exclude separate runs.

This scope does not cover every optional native target with Limited C++.
Two extra probes of unchanged `native_execution_gate_driver` and
`native_snapshot_capture_driver` still fail strict diagnostics for incomplete
initializers or signedness. Both also failed on the baseline and passed the
ordinary build. An additional syntax probe of the unchanged resident
journal driver failed on earlier code using default parameters, mutable
static state, object assignment and ordinary moves. The journal driver
passed ordinary CTest, and the updated MessagePack round-trip fixture
passed both builds. The historical Python edge, live test session, evidence
reader and legacy gate still contain virtual interfaces outside the
production graph. The separate Telegram package ran its own loopback tests.
This run covers Linux x86-64. ARM, macOS and paid model endpoints were
outside the run.

The linked build and an independent audit produced matching SHA-256 digests for
all 178 object pairs. Each strict invocation retained its warning policy,
exception mode and source roots. The audit left all 99 existing SDK stamp
timestamps unchanged. The strict Ninja dependency records include 532 of
540 changed C++ implementation, header and definition files, including
every changed test file in that set. The eight outside are the demo plan
driver, Python edge header and session, the exported file registry scope
and four optional live bridge files. The local coverage inventory names
each file. The 214 warnings in the ordinary AST pass came from 29 files
unchanged since the baseline. No warning was disabled for the strict build.

The parameter check uses the Clang AST and the written declaration of a
parameter pack. The baseline had 14 over-limit source positions, counting
declarations and definitions separately. Clang Query also checked 17
additional source files from the optional live bridge and historical demo.

### Behavior against independent sources

* Five private installations replayed eight SSE turns and eight file-read
  turns each, including warm-up. All 24 HTTP request bodies per installation
  matched after replacing the temporary root path. Raw bodies retained key
  order and whitespace. History and provider facts matched. The initial
  three-way discovery test had 19 domains, 111 entries and identical
  results for all 40 queries.
* The two binaries that changed after bounded reservation were the resident
  and `_pal_checklist.so`. Each of the five installations produced the same
  194 cursor observations as its portable Checklist implementation.
  The probes included rejection, clear, completion, generation isolation
  and plans of 1, 15, 16, 17, 32 and 64 steps.
* The independent installed oracle passed 28 cases. Legacy expectations
  account for scheduler-only lifecycle metadata and the indirect
  `inject_skill` route. The native result stays intact. On the same socket,
  status returned while generation was held, pending messages joined in
  order and restart restored the settled conversation.
* The historical demo's 13 literal comparisons still return `DIFFERENCE`
  against frozen Python `278746586`. The two native revisions produced the
  same observable differences in all 13 cases. The [behavioral audit](../tests/isolated_demo/developer/accept_legacy_matrix.py)
  checked explicit prompt, event and recovery differences, including 265
  messages, 83 requests, 284 tool records, 10 outbox records, nine
  deliveries and 13 closures per revision. Both rejected the illegal
  scenario before execution. Original reports remain in the local evidence.
* Private integrations included the previous installation upgrade,
  enhanced Shell, browser assets, 57 Telegram and relay loopback cases,
  and eight exported File Core drivers. They used no real provider account,
  remote device or live bot.

### Formal checks and memory

The native TLC suite covered 409 configurations. Its report counts 386 safety
checks, 1,099 mutant checks, 25 successful file checks and 23 expected file
counterexamples. The repository TLC suite passed all 173 active cases
(81 positive, 82 negative and 10 witnesses), with seven generated relations
checked and seven retired cases excluded. All 250 recorded input file
hashes still match. No state-machine definitions changed. These finite
models cover the declared relations and bounds.
Runtime guards, ordering and I/O outcomes still require tests. The
checkpoint follow-up ran the journal checks again. All 12 safety cases
and all 34 expected counterexamples passed, including the reset models.

* Clang 19 ASan and UBSan passed the 42 non-sidecar fixture tests with
  leak detection enabled. Kernel fixtures also passed TSan and the phase
  corpus. The native and bubblewrap sidecar cases passed with the parent
  instrumented and separately with the Python child under ASan and UBSan.
  The latter required an ASan-first Python launcher and child-only leak
  detection disabled. The unsuppressed child findings are recorded below.
* Unsuppressed Valgrind Memcheck on 14 lifecycle and phase drivers and on each of
  the five private resident builds found zero memory errors, definite, indirect or
  possible losses, and zero open nonstandard descriptors. Each resident
  ran a warm-up plus two complete read-file turns, six model submissions
  in total, then shut down. Reachable bytes were 6,491 / 6,491 / 6,500
  in baseline, ordinary and strict order, then 6,491 / 6,497 in
  the optimized ordinary and strict builds. The checkpoint round-trip
  fixture freed all 10,477 allocations under Memcheck. Child processes were measured
  separately.
* **CPython retained definite losses at exit.** Under CPython 3.13.5 with
  `PYTHONMALLOC=malloc`, the same 993 protocol inputs produced identical
  outputs and 399,309 definitely lost bytes in 7,482 blocks in all three
  builds. The 30 loss records with `_pal_sidecar` frames totalled 1,444
  bytes, all under `PyModule_AddIntConstant`. A C extension using only
  CPython and the same constant declarations reproduced the distribution.
  In a separate one-process stress run, one and 20 passes both reported
  401,752 bytes in 7,530 blocks. This bounds the observation to these
  inputs. No suppression file was used.

## Size and performance

The following tables preserve the initial measurements at `6a578f87f`.
The [follow-up](#follow-up-on-branch-prediction) compares the same ordinary
build with the subsequent optimization and reports the final sizes.

Debian 13 x86-64, Ryzen 5 7640HS, Clang 19.1.7, Release `-O3`, Lease
checking enabled in all three builds. Each release prefix has 25 distinct
ELF files. Sizes below count each file once and exclude symlinks, wheels
and build artifacts. GNU `size -A -d` reports section bytes.

| Bytes | Baseline | Ordinary | Strict |
| --- | ---: | ---: | ---: |
| All files | 42,104,384 | 44,948,688 | 50,097,376 |
| All `.text` | 25,125,085 | 26,502,750 | 29,205,611 |
| Resident `.text` | 11,306,063 | 11,796,719 | 12,933,423 |
| Model host `.text` | 5,049,117 | 5,431,325 | 6,113,532 |
| IR `.text` | 374,981 | 350,239 | 375,279 |

Ordinary total bytes grew by 6.76% and combined code by 5.48%.
IR code shrank by 6.60%. Strict code grew by 16.24% over baseline.
The strict SDK sees `-UNDEBUG` with Lease checking enabled and logs checked
reinterpretations, including addresses. Keep those diagnostics private.
These measurements include their cost wherever they execute.

The resident and model host together account for 872,864 of the 1,377,665
extra code bytes in the ordinary build. Grouping demangled text symbols by
outer name shows 219 `port::Methods::adapt` entries (140,701 bytes) in the
resident. The model host has 337 FF `Once` call operators (171,050 bytes)
and 123 `bind_once` entries (120,354 bytes). In the strict build,
`lcpp::move` symbols occupy 248,371 resident bytes and 135,644 model host
bytes. These are gross counts from `llvm-nm-19` restricted to ELF
function entries in `readelf -sW`, with matching address and size pairs
counted once per image. Removed code, inlining and layout changes
prevent attributing the net increase to any one function.

### Installed resident

The [local benchmark](../scripts/native/live/benchmark_runtime.py) opens a
socket, sends a request, receives the terminal answer and closes the socket
for each turn. SSE makes one loopback model call. Read file makes two with
a tool execution between them. No real provider latency is included.

Each cell combines 12 fresh sessions with one warm-up and 20 timed turns
per session. Each of the six build orders ran twice, alternating workload
order on CPUs 1–4. Latency percentiles pool the 240 turns per cell. CPU
time uses resident process ticks divided by the turn count, including a
one-second settling period. Memory columns show median resident samples
after warm-up and after settling. They exclude child processes.

| Workload | Build | p50 ms | p95 ms | p99 ms | CPU ms/turn | RSS KiB | PSS KiB |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| SSE | Baseline | 1.917 | 3.185 | 3.685 | 1.917 | 42,680 → 44,716 | 29,329.5 → 31,361.5 |
| SSE | Ordinary | 1.926 | 3.086 | 4.036 | 2.083 | 43,176 → 45,204 | 29,951 → 31,979 |
| SSE | Strict | 1.993 | 3.264 | 4.006 | 1.958 | 44,282 → 46,316 | 31,025.5 → 33,059.5 |
| Read file | Baseline | 3.307 | 4.757 | 5.421 | 3.625 | 43,458 → 46,586 | 30,102 → 33,208.5 |
| Read file | Ordinary | 3.482 | 4.866 | 5.262 | 3.833 | 43,948 → 47,018 | 30,706.5 → 33,770.5 |
| Read file | Strict | 3.516 | 4.880 | 5.427 | 3.958 | 45,142 → 48,288 | 31,907.5 → 34,995.5 |

The ordinary SSE median rose 0.5% with six slower pairs out of 12.
The ordinary read-file median rose 5.3% (about 0.175 ms) with 11 slower
pairs. A second two-build comparison of 12 sessions each put read file
at 3.411 and 3.430 ms, only 0.55% apart with seven slower pairs. SSE
changed by −0.65% with five slower pairs. The magnitude of the first
read-file difference did not repeat. In the initial comparison, settled RSS
rose 488 KiB and 432 KiB respectively. The read-file p99 fell about 0.16 ms.
With only 240 turns, a few observations dominate p99.

For a check on session variation, take the median of the 12 paired percentage
changes in session medians. Resample those pairs with replacement 20,000
times using seed 31. The 2.5th and 97.5th bootstrap percentiles give these
exploratory ranges. They describe this host and run schedule only.

| Workload | Ordinary vs baseline | Strict vs baseline |
| --- | ---: | ---: |
| SSE | +0.45% [−3.32%, +2.51%] | +3.02% [+0.08%, +6.05%] |
| Read file | +5.86% [+1.65%, +9.22%] | +3.64% [−0.97%, +10.25%] |

### Resident hardware counters

A separate pass used `perf stat` in user mode, one permutation cycle with
six sessions of 20 measured turns per cell. Collection started after warm-up
and ended before settling. Counters attached only to the resident with
inheritance disabled. All sessions had the same 12 resident threads at both
boundaries and more than 95% running time per event. Counts are median
values per turn. Rates use medians of the session ratios. MPKI is the
reported `L1-icache-load-misses` per thousand instructions.

| Workload | Build | Instructions | Cycles | L1 instruction misses | MPKI | Branch miss rate |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| SSE | Baseline | 16,091,645 | 6,776,759 | 9,344 | 0.582 | 2.167% |
| SSE | Ordinary | 16,010,693 | 6,925,638 | 7,082 | 0.442 | 2.270% |
| SSE | Strict | 16,287,487 | 7,073,852 | 7,444 | 0.457 | 2.307% |
| Read file | Baseline | 29,178,484 | 12,330,508 | 16,755 | 0.574 | 2.220% |
| Read file | Ordinary | 29,006,369 | 12,473,769 | 13,276 | 0.457 | 2.303% |
| Read file | Strict | 29,503,327 | 12,778,655 | 13,820 | 0.468 | 2.368% |

The ordinary build recorded 24.2% fewer L1 instruction misses for SSE and
20.8% fewer for read file. Cycles increased by 2.2% and 1.2%, with slightly
higher branch miss rates. The counters do not establish a single cause
for the end-to-end latency change.

### Isolated components

The [round fixture](../tests/isolated_demo/developer/round_benchmark.cpp)
ran against each build on CPU 3. The baseline also used the updated
fixture with exceptions disabled. Each value is the median of six means
over 50,000 streaming updates in microseconds. All trials retained the
original base address and prefix count.

| Prefix messages | Baseline | Ordinary | Strict |
| ---: | ---: | ---: | ---: |
| 100 | 0.4987 | 0.4827 | 0.5059 |
| 10,000 | 0.4942 | 0.4721 | 0.4963 |

The [Responses fixture](../tests/isolated_demo/developer/responses_pipeline_benchmark.cpp)
checked parser agreement before timing. Each cell lists baseline / ordinary /
strict p50 in microseconds, taking the median of 30 runs per build and mode
(five per permutation, CPU 3). Automatic mode enables the compiled CPU
dispatch. The raw CSV retains p95 and CPU times.

| Input | Bytes | Iterations/run | Automatic µs | Scalar µs |
| --- | ---: | ---: | ---: | ---: |
| `delta` | 151 | 25,000 | 0.711 / 0.681 / 0.742 | 0.691 / 0.691 / 0.762 |
| `long_en` | 131,221 | 60 | 9.727 / 9.658 / 9.748 | 56.674 / 56.688 / 56.804 |
| `items_en_1` | 131,347 | 60 | 16.095 / 16.084 / 16.205 | 62.740 / 62.905 / 63.095 |
| `items_en_32` | 7,519 | 1,063 | 64.418 / 63.300 / 64.618 | 64.328 / 63.852 / 65.549 |
| `items_en_128` | 214,043 | 50 | 342.046 / 333.805 / 339.466 | 410.601 / 402.050 / 406.318 |
| `items_en_1024` | 237,619 | 50 | 2,285.999 / 2,248.336 / 2,285.839 | 2,277.664 / 2,270.061 / 2,305.140 |
| `long_zh` | 131,221 | 60 | 25.236 / 25.357 / 25.497 | 110.187 / 111.433 / 111.494 |
| `items_zh_1` | 131,347 | 60 | 31.307 / 31.372 / 31.633 | 116.619 / 117.835 / 117.966 |
| `items_zh_32` | 7,519 | 1,063 | 65.054 / 63.816 / 65.154 | 65.720 / 65.024 / 66.541 |
| `items_zh_128` | 214,043 | 50 | 370.692 / 359.051 / 364.962 | 494.094 / 488.383 / 492.646 |
| `items_zh_1024` | 237,619 | 50 | 2,302.650 / 2,272.941 / 2,315.084 | 2,318.073 / 2,319.190 / 2,364.148 |

Streaming updates cost about 3–4% less in the ordinary build. The
automatic parser took about 3% less time on 128 Chinese items and 0.5%
more on a single long Chinese string. Neither microbenchmark measures
the tool round trip.

## Follow-up on branch prediction

The unmodified migration showed more retired branch misses in the initial
20-turn comparison, by 4.5% for SSE and 3.2% for read file. A separate
six-session measurement of AMD branch events repeated the SSE change
(68,420 to 70,783 misses per turn). The count of direction mismatches rose
by 2,199 and mispredicted indirect branches by 41. Read file varied between
runs, including a 0.5% decrease on this second pass. These events overlap.
Do not add them or attribute the difference to indirect dispatch alone.

Cycle-sampled branch stacks found misses in allocation, moves and JSON
construction as well as application code. These are samples of recent
branches, biased toward taken jumps. They help choose work to remove.
They cannot account for every miss. Callgrind on an isolated eight-turn
SSE session also found repeated container growth under journal saves.
Both traces had 2,776 object insertions. The direct edge from
`ValueReader::add` to the array growth routine `_M_realloc_append` went
from 898 calls to zero. Growth of the parser stack itself was unchanged
at 272 calls. These are observations of the recorded workload only.
Callgrind's simulated predictor differs from this processor's hardware.

[The MessagePack reader](../src/persistence/values.hpp) now uses the decoded
member count to reserve space before the first insertion, after checking
the depth and node limits. The initial reservation stops at 16 members
per frame even when the announced count is much larger. Valid larger
containers continue growing. This keeps the initial cost of a truncated
header bounded. Duplicate keys still fail before reading their value.
The allocation occurs during writes too. In both eight-turn traces the
[save path](../src/persistence/journal.hpp) ran 24 times. It decodes
the captured [changed rows](../src/history/turn_table.hpp) before it
constructs and encodes a delta or base record. The [model upload
packer](../src/model/shapes/frozen_projection.hpp) ran eight times and
requested an upload arena once in each trace. Its 256 KiB starting size
and 4 MiB per-block limit apply to eligible wire prefixes. The separate
[closed Responses checkpoint experiment](../src/persistence/README.md#closed-responses-wire-checkpoint-experiment)
remains a test fixture. Production restoration still uses IR.

The [checkpoint test](../tests/isolated_demo/developer/checkpoint_msgpack_driver.cpp)
round-trips bytes through the actual writer and reader, including ordered
maps, nested arrays and both sides of the reservation threshold. It checks
malformed counts, nesting limits and rejected non-JSON data too.

With 20 turns from the synthetic read-file fixture, isolated median decode
time fell from 176.0 to 145.1 µs. SSE fell from 52.4 to 45.9 µs.
Each of eight samples repeatedly decoded and discarded the same input.
The benchmark checked exact re-encoding before timing. This measures
decoder throughput with a warm input. A real turn also performs request
assembly, transport, scheduling, persistence and delivery.

Memcheck counted total heap calls with one, 11 and 21 decodes per process.
Both ten-decode increments agreed, removing fixed setup, file read and
initial byte verification costs. The 20-turn SSE fixture went from 954
to 610 allocations per decode and from 50,715 to 33,835 cumulative bytes.
Read file went from 3,174 to 1,690 allocations and from 203,259 to
109,699 cumulative bytes. These counts include copying the input into
the reader and freeing all temporaries. They describe allocation traffic
separately from resident memory use.

### Matched release runs

All rows here use ordinary Release flags. Baseline is `c0d02e2b0`,
Migrated is `6a578f87f` and Reserved is `f2f68abc8`. The 20-turn pass
keeps the same measurements and rotates all six orders with the reserved
build in the third slot of the comparison. The 80-turn pass alternates
the two migration builds in six sessions per workload for each measurement.
Counts are per timed turn. The loopback assertions check the model calls,
tool results and settled history on each run.

| Turns per session | Workload | Build | p50 ms | p95 ms | p99 ms | Instructions M | Cycles M | Branches M | Misses | Miss rate | L1 instruction misses |
| ---: | --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 20 | SSE | Baseline | 1.908 | 3.012 | 4.022 | 16.07 | 6.87 | 3.18 | 70,614 | 2.217% | 9,382 |
| 20 | SSE | Migrated | 1.890 | 3.138 | 3.998 | 15.98 | 6.93 | 3.17 | 73,066 | 2.308% | 7,088 |
| 20 | SSE | Reserved | 1.857 | 3.009 | 4.204 | 14.96 | 6.50 | 2.97 | 65,507 | 2.207% | 7,189 |
| 20 | Read file | Baseline | 3.348 | 4.848 | 5.716 | 29.17 | 12.35 | 5.78 | 130,688 | 2.261% | 16,741 |
| 20 | Read file | Migrated | 3.411 | 4.887 | 5.537 | 29.00 | 12.50 | 5.75 | 131,499 | 2.287% | 13,269 |
| 20 | Read file | Reserved | 3.145 | 4.568 | 5.474 | 27.30 | 11.98 | 5.42 | 128,469 | 2.370% | 12,623 |
| 80 | SSE | Migrated | 3.355 | 5.340 | 6.680 | 34.26 | 12.10 | 6.91 | 92,461 | 1.338% | 7,102 |
| 80 | SSE | Reserved | 3.113 | 4.858 | 5.648 | 31.40 | 11.30 | 6.35 | 88,000 | 1.383% | 7,179 |
| 80 | Read file | Migrated | 5.962 | 8.549 | 9.111 | 58.19 | 20.97 | 11.71 | 161,287 | 1.377% | 15,523 |
| 80 | Read file | Reserved | 5.588 | 8.324 | 8.775 | 54.10 | 19.56 | 10.92 | 150,897 | 1.382% | 14,024 |

Against the original `c0d02e2b0`, the final build cut the pooled 20-turn
median by 2.7% for SSE and 6.1% for read file. Ten of 12 SSE sessions
and eight of 12 read-file sessions had lower medians. Applying the same
paired bootstrap as above gave a median change of −2.76% [−6.34%, −0.64%]
for SSE and −5.58% [−9.91%, +2.77%] for read file. The read-file range
includes zero. Treat its speedup as a point estimate for this run.

Against the same migration without reservation, retired branch misses
and cycles per turn decreased in every one of the 24 paired hardware
sessions across the two workloads and two session lengths. A second
20-turn pass with AMD events measured 7.5% fewer retired branch misses
for SSE and 5.4% fewer for read file. Direction mismatches fell by
4,888 and 6,303 per turn. Indirect branch misses fell by 406 and 855.
This is consistent with avoiding work in allocation and container growth.
Code placement, allocator behavior and branch history also vary between
executables.

Read the count alongside the percentage. With 80 turns, SSE retired
8.0% fewer branches and suffered 4.8% fewer misses. The fraction missed
rose from 1.338% to 1.383%. Read file retired 6.8% fewer branches with
6.4% fewer misses. Its miss rate also edged up. Both workloads spent
about 6.7% fewer cycles per turn.

Twenty-turn p50 fell by 1.8% on SSE and 7.8% on read file. Eight of
12 SSE pairs and nine of 12 read-file pairs were faster. SSE p99 increased
by 0.206 ms on that pass. In longer sessions all six paired medians
improved for both workloads, by 7.2% and 6.3% on the pooled p50. The p99
increase did not repeat. The largest shift in median settled RSS against
the unoptimized migration was 122 KiB. On 20 turns the optimized process
still used 426 KiB more than the original baseline after SSE and 516 KiB
more after read file. These local measurements do not predict network
latency or guarantee a tail improvement.

### Final image sizes

| Bytes | Baseline | Final ordinary | Final strict |
| --- | ---: | ---: | ---: |
| All files | 42,104,384 | 44,953,880 | 50,103,280 |
| All `.text` | 25,125,085 | 26,503,934 | 29,206,971 |
| Resident `.text` | 11,306,063 | 11,796,831 | 12,933,615 |
| Model host `.text` | 5,049,117 | 5,431,325 | 6,113,532 |
| IR `.text` | 374,981 | 350,239 | 375,279 |

The change to the reader shifted total ordinary `.text` by +1,184 bytes
relative to the initial migration across all 25 ELF files.

## Reproduction notes

Use separate source trees for `c0d02e2b0` and this revision. Follow the
[native build notes](../src/README.md#limited-c-migration) with the pinned
dependency roots, Ninja, Clang 19 and exported compilation databases.
Use Release, Bootstrap on, App off, model exceptions off, Lease checking
on and the channel language edge on. Use tests and bubblewrap for the test
trees. For the private installation trees turn both test flags off and keep
the [bundle checks](../scripts/native_bundle.py) enabled.

The local run used `build/031/old` for the reference, `build/031/regular`
for ordinary and `build/lcpp031` for strict. Only strict set
`PAL_NATIVE_LIMITED_CPP_ALL=ON`, `PAL_NATIVE_LIMITED_CPP_DIR` and
`CLANG_HEADERS` for LLVM 19. The commands below derive the strict fixture
list from the two code revisions. A file can appear under several targets
with different flags, so keep every matching compile command.

The following Bash commands use those configured trees and a fresh output
path for each TLC run. Set `JACQUARD_ROOT` to the pinned checkout and
`TLA2TOOLS_JAR` to the pinned JAR. The four Python batches also require
the [test inputs](../scripts/run_test_batch.py), including isolated local
prefixes, Portal drivers, the frozen Python tree and loopback fixtures.

```bash
set -eu
ordinary=build/031/regular
strict=build/lcpp031
python3 - "$strict" <<'PY'
import json, shlex, subprocess, sys
from pathlib import Path

build = Path(sys.argv[1]).resolve()
diff = subprocess.check_output(
    ["git", "diff", "--name-only", "c0d02e2b0", "f2f68abc8", "--", "tests"],
    text=True,
)
changed = {Path(f).resolve() for f in diff.splitlines() if f.endswith(".cpp")}
targets = set()
seen = set()
for entry in json.loads((build / "compile_commands.json").read_text()):
    source = (Path(entry["directory"]) / entry["file"]).resolve()
    if source in changed:
        seen.add(source)
        args = shlex.split(entry["command"])
        obj = Path(args[args.index("-o") + 1])
        targets.add(next(p[:-4] for p in obj.parts if p.endswith(".dir")))
if seen != changed or len(seen) != 52 or len(targets) != 53:
    raise SystemExit("Check the configured fixture inventory")
(build / "selected-targets.txt").write_text("\n".join(sorted(targets)) + "\n")
PY
mapfile -t fixtures < "$strict/selected-targets.txt"
cmake --build "$ordinary" -j 4
ctest --test-dir "$ordinary" --output-on-failure
python3 scripts/native/check_limited_cpp.py "$strict" -j 4 \
  --reference-build build/031/old --targets "${fixtures[@]}"
cmake --build "$strict" -j 4 --target pal-native-bundle "${fixtures[@]}"
python3 - "$strict" <<'PY'
import json, re, subprocess, sys
from pathlib import Path

build = Path(sys.argv[1]).resolve()
targets = set((build / "selected-targets.txt").read_text().splitlines())
ctest = ["ctest", "--test-dir", str(build)]
tests = json.loads(subprocess.check_output([*ctest, "--show-only=json-v1"]))["tests"]
selected = [t["name"] for t in tests
            if t.get("command") and Path(t["command"][0]).name in targets]
if len(selected) != 44:
    raise SystemExit("Check the linked fixture inventory")
pattern = "^(" + "|".join(map(re.escape, selected)) + ")$"
subprocess.run([*ctest, "--output-on-failure", "-R", pattern], check=True)
PY
python3 scripts/native/check_parameter_limit.py "$ordinary" --targets all
python3 scripts/native/check_parameter_limit.py "$strict" --targets "${fixtures[@]}"
for batch in core-a core-b bunshin-a bunshin-b
do
  python3 scripts/run_test_batch.py "$batch"
done
python3 scripts/run_tlc.py --jar "$TLA2TOOLS_JAR" --output test-logs/recheck-tlc
python3 scripts/run_native_tlc.py --jar "$TLA2TOOLS_JAR" \
  --jacquard "$JACQUARD_ROOT" --build "$ordinary" --cxx clang++-19 \
  --output test-logs/recheck-native-tlc
```

For resident memory checks, select each private installation in
`PAL_NATIVE_RELEASE_TEST_PREFIX`, set `PAL_NATIVE_PYTHON_EXECUTABLE` to
its interpreter and run that interpreter with
`-m scripts.native.live.benchmark_runtime --messages 2 --workload read-file --native-execution --memcheck`.
For the checkpoint measurements, use the same CMake configuration for
each revision. Use the ordinary compiler for all three, set the prefix
to each isolated installation and run the loopback fixture with
`--native-execution`, `--workload sse` or `--workload read-file`, and
`--messages 20` or `--messages 80`. The local measurement helpers keep
hardware and latency passes separate. They use the counter group
`instructions:u,cycles:u,branches:u,branch-misses:u,L1-icache-load-misses:u`
with inheritance off and reject event running time at or below 95%.

Start with `test-logs/pal-lcpp031/summary.json` for the local evidence.
The directory also holds the command inventory, raw legacy comparisons,
memory reports, benchmark samples and run helpers. Run
`sha256sum --quiet -c SHA256SUMS` inside it to verify the files. Git
ignores this directory.
