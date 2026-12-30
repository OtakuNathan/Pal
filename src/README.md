# Pal C++20 resident

Start with [bootstrap](bootstrap/README.md) for the `pal-native` executable,
[kernel](kernel/) for turn scheduling, [history](history/) for context
ownership and [model](model/README.md) for endpoint development. Run CMake
from the repository root with `-S src`. The production build enables
`PAL_NATIVE_BUILD_BOOTSTRAP` and disables `PAL_NATIVE_BUILD_APP`.

The [Python package](../python/pal/) launches the installed resident and
supplies plugin and service integrations. The [native Plugin Hub](../docs/native_sidecar_migration.md)
uses independent Portal processes even in the full installed composition. Old Python host fixtures and
the optional differential driver are isolated from the production launch.
See the [cutover plan](../docs/native_resident_cutover_plan.md) for the
release gates and [MIGRATION.md](MIGRATION.md) for the early prototype.

## Limited C++ migration

Use a separate Ninja build with Clang 19 and the same pinned native
dependencies as the normal bundle. Follow the [SDK setup](model/README.md#optional-limited-c-check-for-compact-admission).
Setting `PAL_NATIVE_LIMITED_CPP_DIR` enables the SDK transfer primitive
and the checked Compact admission and archive redaction targets. The identity
projection test compiles the header with the same checks. Only the PCRE2
byte-view adapter receives the reinterpretation capability. Leaving the
directory unset retains a normal C++ build without the SDK.

For a full check, configure another native bootstrap build with both
`-DPAL_NATIVE_LIMITED_CPP_DIR=/absolute/path/to/limited_cpp` and
`-DPAL_NATIVE_LIMITED_CPP_ALL=ON`. This mode is experimental. It enables
the plugin and the SDK warning policy with `-Werror` across Pal targets. CCTZ is built
as an external dependency. Full checks grant allocation and construction
only to the fallible unique-owner factories in `include/pal_native/storage`.
Reinterpretation is scoped to the SQLite, byte, libuv and POSIX adapters,
plus the archive redactor's PCRE2 view. The independently packaged
Telegram provider has its own build.

Run `python3 scripts/native/spec/check_lane_protocols.py --jacquard <source>
--jar <tla2tools.jar> --output <results>` to regenerate the checked atomic
relations in memory, compare their configurations and run TLC, including
the existing per-ticket and publication safety models. The finite models
do not prove C++ memory ordering or the runtime incarnation comparison.
The blocking-reply driver also tests exact ticket reuse, rejection of stale
and duplicate publication, type mismatches, and concurrent consumers.
The tool completion driver exercises inline and delayed replies, concurrent
submission and reply, duplicate arrivals and the libuv send return fence.
The last distinct arrival publishes both payloads to the loop owner.

```sh
python3 scripts/native/check_limited_cpp.py build/strict -j 4
cmake --build build/strict --target pal-native-bundle -j 4
```

Pal declarations and definitions, including lambdas, take at most ten
formal parameters. Group related values around their owner and lifetime.
Keep access rights visible at the call site. Run this independent Clang 19
AST check on a built Ninja tree. It includes the production bundle by
default. Pass additional fixture targets after `--targets`. Parameter pack
instantiations count by the written declaration.

```sh
python3 scripts/native/check_parameter_limit.py build/strict -j 4
python3 scripts/native/check_parameter_limit.py build/ordinary --targets all
```

The strict audit accepts the same `--targets` option to compile additional
fixture units and their dependencies with the bundle checks. The audit checks
the reviewed ABI header inventory under each effective `TRUSTED` directory.
A new file in those directories needs an explicit review. Keep policy and
validation in the checked caller and restore types before returning from the
adapter. The plugin trusts every sibling in a granted directory.

For migration comparisons, add `--reference-build build/ordinary` to the
audit command. Point it at a normal Ninja bundle configured with the same
options, even in another checkout. The audit compares translation units,
target ownership, exception flags, Lease checks and assertion settings.
It checks multiplicity so compiling a different source twice cannot replace
a missing unit.

Use [Limited C++](https://github.com/OtakuNathan/limited_cpp) with the
standalone assignment policy from `78101b7` and all checks through **LCPP031**.
Keep each assignment in its own statement. An `if` initializer such as
`if (code = step(); code != SQLITE_OK)` keeps the update separate from the
comparison. Preserve short-circuit order when splitting a chain of calls.
Only pure-data POD structs qualify for the trivial assignment exemption.
Pointer fields, including nested pointers, disqualify the whole struct.
The SDK checks for discarded `std::exchange` results in the same pass as
object assignment. Use extraction to take a pending value or call a detached
callback. For replacement alone, construct a new value, fill a vacant slot
or use the owning type's state transition. Both the strict build and the
audit compile [positive and negative examples](../scripts/native/limited_cpp/contract.cpp)
with Clang's diagnostic verifier. The probe also checks LCPP020–031,
including nested void pointers and dependent overload resolution. Use an SDK
with the dependent member-call fix. The audit checks the expanded flags
from the SDK's `cmake/warnings.rsp` against the minimum policy.

The Limited C++ audit compiles each production translation unit in the bundle
graph even if one of its link dependencies fails. It requires a freshly
configured Ninja build tree and runs the generated header commands from
that tree. Do not build in that directory concurrently. Objects and
diagnostics go under `limited-audit/`. A failed check exits nonzero. The
`cmake --build` command is the actual bundle build. A successful audit alone does
not cover linking, behavior, or runtime activation.

With `PAL_NATIVE_BUILD_TESTS=ON`, the strict build also exposes the two
independent resident corpora and the Ollama codec probe as CMake targets.
This gives each fixture its own checked compile command. Keep running the
standalone scripts too, since they exercise additional sanitizer and
exception configurations.

```sh
cmake --build build/strict --target pal-native-standalone-fixtures -j 3
ctest --test-dir build/strict -R '^native_kernel_.*_fixture$' --output-on-failure
PAL_NATIVE_OLLAMA_CODEC_DRIVER="$PWD/build/strict/native_ollama_codec_fixture" \
  python -m pytest -q tests/isolated_demo/developer/test_native_ollama_codec.py::test_ollama_codec
```

Set `PAL_NATIVE_CATALOGUE_LEGACY_ROOT` to an independent legacy checkout to
include its embedding client in the comparison. The codec test compiles a
local driver when no checked executable is selected.

## Differential testing

The optional [live Portal transport](live/README.md) and the
[comparison adapters](../tests/native_support/) support private tests.
Run these in isolated roots. Use the independent CLI for production checks.

The driver is `pal-native-demo <native|differential|measure> <script> <wire>`
(`pal_native/demo.hpp`). It creates a fresh private experiment directory, selects the
immutable fixture corpus once, opens the native `PythonEdge`, spawns the production
Python reference adapter as a *separate* process, posts the corpus' ingress envelopes,
forces the script's fixture rendezvous, joins the resident before closing the edge,
then reads both evidence artifacts and compares them field for field.

## Provenance (pinned, never fetched)

| Component | Revision | Role |
| --- | --- | --- |
| Flux Foundry | `08300b3fc7240a810651549ecfa4fa898b99f027` | bounded FF/libuv loop (not a second event loop) |
| Jacquard | `1a5176486bb1bb6396ec03733e823d937f370933` | generated production DSL (`smgen`) |
| Lease | `f99738a73fdfef0fcd3684b6e63e746273283345` | resident access handles |
| Portal | `18a6752d07e89c9ef96e1b1076dff4e148371c1f` | typed in-process Python calls and callbacks |
| Pal Python environment | `8ad7788cc32a2d95431adbfe3dedd9a1ac89ac00` | retained effect implementations, encrypted storage, differential oracle |

Each pin is supplied as a *local source override* through an explicit CMake cache
variable; the project never resolves a pin over the network. A missing pin is an input
blocker that fails configuration with the variable, the pin and the purpose, never a
silent substitution. `pal-shell-native` is precedent only; Jacquard generated spec
checks are structural evidence, not proof of I/O correctness.

## Build

The C++ pins are header-only. Use the pinned Flux Foundry and Jacquard trees
and a Portal checkout based on the pin with the [local Python binding extension](edge/README.md).
The system link dependencies are libuv and the development/embed library for
the selected Pal interpreter. The interpreter must import the pinned Pal source
and its Python dependencies; it serves both the native owner and the separate
reference process.

Building the resident bootstrap also requires libarchive 3.3 or newer
with ZIP support, OpenSSL Crypto and toml++ headers. On Debian install
`libarchive-dev` for the headers and linker metadata. Use the CMake
`LibArchive_INCLUDE_DIR` and `LibArchive_LIBRARY` cache entries for
a private installation. The executable requires the corresponding
libarchive runtime at launch.

```sh
cmake -S src -B build/native_core -G Ninja \
  -DPAL_NATIVE_FF_INCLUDE_DIR=<flux-foundry checkout root> \
  -DPAL_NATIVE_JACQUARD_INCLUDE_DIR=<jacquard/include> \
  -DPAL_NATIVE_LEASE_INCLUDE_DIR=<lease checkout root> \
  -DPAL_NATIVE_PORTAL_INCLUDE_DIR=<patched portal checkout root> \
  -DPAL_NATIVE_PYTHON_EXECUTABLE=<pal python>
cmake --build build/native_core -j 4
```

The `pal-native-demo` target lists its fixture, edge, reference and evidence
sources explicitly. The standalone resident has its own build graph.
Adding a resident translation unit does not add its dependencies to the demo.

The developer corpus (this module only, no pinned externals required):

```sh
cmake -S src -B build/native_core-tests -G Ninja -DPAL_NATIVE_BUILD_APP=OFF
cmake --build build/native_core-tests -j 4
ctest --test-dir build/native_core-tests --output-on-failure
# or through the repository harness:
python -m pytest tests/isolated_demo/developer -q
```

## Run

```sh
pal-native-demo differential ordinary openai_completion
pal-native-demo differential ordinary anthropic_messages
pal-native-demo differential priority_and_barriers openai_completion
pal-native-demo differential stale_teardown openai_completion
pal-native-demo differential stop_before_accept openai_completion
pal-native-demo differential stop_after_accept openai_completion
pal-native-demo differential restart openai_completion
pal-native-demo differential revoked_tool openai_completion
pal-native-demo differential outbox_rejection openai_completion
pal-native-demo differential remote_failure openai_completion
pal-native-demo differential transport_loss openai_completion
pal-native-demo measure long_history openai_completion
```

Exit codes: `0` the requested run completed with its expected observations, `1` a
difference or environment/dependency gap (with a reason), `2` illegal input before any
state is opened. Script/wire/mode names are the `Replay`/`Wire`/`RunMode` enumerator
spellings; `measure` runs only `long_history`, `differential` runs every other script,
`native` runs one writer without a reference (`restart` needs two supervised writers).

Queues and edge capacity are fixed finite constants in `demo/demo_input.hpp`: the CLI
exposes no runtime option, so queue pressure is reproducible.

## Evidence and report

Each run writes one fresh private directory under the system temporary directory:

```
pal-native-demo-<pid>-<attempt>/
  report/report.txt          deterministic report: verdict, checks, differences,
                             unavailable observations, measurements, record counts,
                             reproduction commands
  report/reference.{stdout,stderr}   reference adapter output
  native-root/  reference-root/      distinct mutable roots
  native-evidence/  reference-evidence/   one logical v1 artifact per run
```

Evidence is read only through `read_evidence` and compared record by record; the driver
never parses private artifact filenames and never normalizes a difference away.

For a separate **external-behavior projection**, read a completed private run:

```sh
pal-native-demo observable ordinary openai_completion <pal-native-demo-run-dir>
```

This command uses the same validated v1 readers, not a raw file parser. It compares
L1 message content and state at admission, close and restore; provider request
content and tools/replay/route configuration; tool calls and results; reply text and
acceptance; delivery outcomes; and closure/checkpoint dispositions. It does not
require equal internal effect counts, lease ordinals, round checkpoint counts or
causal trace links. Generated request IDs, a message's own generated response-item
namespace, and the explicitly generated private archive path have named comparison
rules; other values are compared. Missing or incompatible evidence fails closed.

The projection compares every paired record in each incarnation and lane.
A repeated field difference shows the first record number and an occurrence
count such as `x33`. The report keeps at most 16 diagnostic paths or count
differences and flags truncation. A recurring prompt mismatch does not stop
comparison of subsequent fields or rounds.

The original `differential` verdict still checks strict raw evidence equality. An
`observable projection: MATCH` is **only** a match for the selected projection:
the legacy reference artifact does not identify the original routing handle, and
turn archive metadata, live streaming/presentation timing and unexercised features
remain outside this comparison. It does not waive native invariant checks or prove
complete production parity.

### Diagnose request differences against legacy 27874658

From the repository root, select the clean pinned checkout explicitly. Use
a fresh private output directory and the interpreter with the test dependencies.

```sh
PAL_NATIVE_SINK_REFERENCE_ROOT="$legacy" python tests/native_support/demo/check_observable.py \
  --demo "$demo" --output "$output"
python -m tests.isolated_demo.developer.audit_legacy_provider "$output"
```

The first command returns 1 when the projection differs. Keep that result.
The second command reads a complete 13-case matrix and checks the reference
revision for every process, including both restart processes. It reconstructs
the expected request and prefix using the reviewed repository guidance,
the read_tool to man_tool rename, both file-editing and search instructions
from `52813311` and the durable-memory guidance from `bd1d6cc3`. Each old
passage must occur exactly once. The auditor pins both versions independently
of the runtime. The revoked-tool continuation also requires
the exact do-not-retry guidance. It accounts for the private archive path,
generated request IDs and the native-only routing handle. It fails on other
decoded request changes. It does not compare raw traces, streaming, terminal
delivery or tool execution. A successful diagnosis cannot clear either
original verdict.

For the independent behavior verdict use a fresh output directory and
`python -m tests.isolated_demo.developer.accept_legacy_matrix --demo "$demo" --output "$fresh"`.
This reruns the raw comparisons and checks the complete receipt set. The
revocation and transport-loss fixtures require exact recovery text and
unchanged call identities, effect and retry facts. `behavior.json` records
the acceptance result alongside both original verdicts.

## Python ownership in the isolated fixtures

The standalone fixture executable is intentionally not the full host. Its
private corpus does not exercise all production module/control or sidecar
behaviors. The separate live transport mounts the actual package-completion
source, compact, reset, `/btw`, maintenance and model-change admission using
the existing business service ports. The sidecars, provider adapters, Memory,
prompt IR and their persistence implementations remain independent business
owners. Bunshin's resident client continues to use RPC, not an embedded role
runner. See [live/README.md](live/README.md) for the mixed regression path.
Use fresh private roots for driver runs.

[`tests/native_support/contracts/`](../tests/native_support/contracts/) holds the `python_boundary` public record contracts (`pal_native_corpus.pyi`,
`pal_native_evidence.pyi`, `pal_native_reference.pyi`): the verified fixture streams and
`ScheduleRecord` programs, the v1 evidence writer/reader format, and the reference
adapter's invocation. The driver follows `ScheduleRecord` for the two lease races and
never invents a second script; continuing pre-tool text is a presentation update, so it
takes no outbox slot or delivery record.

## Module layout

`demo/` is this module's implementation:

| File | Responsibility |
| --- | --- |
| `demo_input.*` | positional CLI parsing, name tables, fixed capacities |
| `evidence_compare.*` | identity and field-for-field evidence comparison (pure) |
| `run_plan.*` | per-script driver program: ingress posting, rendezvous, control events, and the shared lease-race programs |
| `report.*` | deterministic report rendering and atomic file publication |
| `supervisor.*` | child spawn/reap/terminate in its own process group, marker polling |
| `memory_metrics.*` | whole-tree PSS/RSS sampling and peak monitoring from `/proc` |
| `stale_receipts.*` | records the typed rejected reductions a scripted program rendezvouses with |
| `plan_driver.*` | executes a plan against `Resident`/`PythonEdge`, forwards traces |
| `incarnation.*` | private supervised-writer process protocol used by `restart` |
| `run.cpp` | `run_demo`: single-writer and restart orchestration, verification, report |
| `main.cpp` | the CLI and the private incarnation entry point |
