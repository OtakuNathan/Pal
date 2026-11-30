# pal-native-core (isolated_demo)

Opt-in, offline, standalone C++20 experiment that runs the accepted native resident
loop against the production Python effect implementations and compares both sides.
Nothing here is part of the Pal Python build, packaging, deployment or entrypoint;
configuring this directory is the only opt-in.

The driver is `pal-native-demo <native|differential|measure> <script> <wire>`
(`pal_native/demo.hpp`). It creates a fresh private experiment directory, selects the
immutable fixture corpus once, opens the native `PythonEdge`, spawns the production
Python reference adapter as a *separate* process, posts the corpus' ingress envelopes,
forces the script's fixture rendezvous, joins the resident before closing the edge,
then reads both evidence artifacts and compares them field for field.

## Provenance (pinned, never fetched)

| Component | Revision | Role |
| --- | --- | --- |
| Flux Foundry | `af454029d77a6d641652cd74674b91b0e5cfc326` | bounded FF/libuv loop (not a second event loop) |
| Jacquard | `d5296bb0dff255f929968d741efe7b69e44f3f0c` | generated production DSL (`smgen`) |
| Portal | `7ae55b01a82ee6acb0fe97ef1990abd32b1d30e0` | CPython embedding and asyncio bridge |
| Pal Python environment | `8ad7788cc32a2d95431adbfe3dedd9a1ac89ac00` | retained effect implementations, encrypted storage, differential oracle |

Each pin is supplied as a *local source override* through an explicit CMake cache
variable; the project never resolves a pin over the network. A missing pin is an input
blocker that fails configuration with the variable, the pin and the purpose, never a
silent substitution. `pal-shell-native` is precedent only; Jacquard generated spec
checks are structural evidence, not proof of I/O correctness.

## Build

The whole application (all three experiment modules plus the pinned externals):

```sh
cmake -S experiments/native_core -B build/native_core -G Ninja \
  -DPAL_NATIVE_FF_INCLUDE_DIR=<flux-foundry/include> \
  -DPAL_NATIVE_FF_LIBRARY=<flux-foundry build>/libff.a \
  -DPAL_NATIVE_JACQUARD_INCLUDE_DIR=<jacquard/include> \
  -DPAL_NATIVE_JACQUARD_LIBRARY=<jacquard build>/libjacquard.a \
  -DPAL_NATIVE_PORTAL_INCLUDE_DIR=<portal/include> \
  -DPAL_NATIVE_PORTAL_LIBRARY=<portal build>/libportal.a \
  -DPAL_NATIVE_PYTHON_EXECUTABLE=<pal python>
cmake --build build/native_core -j 4
```

Every `*.cpp` under `experiments/native_core` except this module's `demo/` directory is
composed into the executable, so a missing sibling implementation surfaces as an
unresolved symbol instead of a silently reduced experiment.

The developer corpus (this module only, no pinned externals required):

```sh
cmake -S experiments/native_core -B build/native_core-tests -G Ninja -DPAL_NATIVE_BUILD_APP=OFF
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

## Deliberately on the Python side

Background handoff, compact, reset, `/btw`, model switch, full maintenance/control,
PluginHost/discovery, proactive work and Bunshin workloads are not exercised or
migrated. There is no live settings, credential, service, channel, production runtime
root, deployment or activation path anywhere in this experiment. The future Bunshin
seam is the existing shared Python agent ports, not a duplicated role runner.

`contracts/` holds the `python_boundary` public record contracts (`pal_native_corpus.pyi`,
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
