# Replacing direct execution tools

## Frozen model input

Pal owns the declaration for read_file, edit_file, write_file and run_shell in
`python/pal/execution/native_direct.json`. Regenerate it from the builtin
provider with `scripts/render_native_tool_surfaces.py`. The enhanced Shell
package generates its own copy using `packaging/render_provider_surface.py`.
Run both scripts with `--check` against the same Pal installation. The package
hook compares the packaged declaration with Pal and independently projects
the provider. The execution facet checks snapshots after registration and
before publication. Role packs may expose only their authorized subset.

Compare the alias, canonical dispatch identity, description and compiled
provider input schema. Keep the original frozen tool order in the resident.
Internal validation schemas, output schemas, delivery handles and result hints
belong to the selected handler. Success or failure changes only subsequent
history. A matching description grants no execution authority.

## Installed switch protocol

Install the matching community package in `plugins/community/remote` and
include the following keys in `config/native_tool_providers.json`. Merge
the provider into the existing roster. Preserve the other grants.

```json
{
  "protocol": "pal.sidecar.v1",
  "execution": true,
  "management": true,
  "providers": {"remote": {}}
}
```

The approved roster and grants are cold configuration. The installed package
needs a matching `plugin.toml`, `sidecar.json`, entrypoint and worker binaries.
The package declares `"post_events":"origin.v1"` and
`"replaces":{"group":"execution.v1","surface":"pal_shell_native/native_direct.json"}`.
The Hub checks the complete group against the host copy. An old pull-based
package stays detached for repair. If enabled, a broken replacement reserves
the group until a successful attach or an explicit detach.
The base file authority survives generation changes. Target selection,
sessions and worker RPC belong to the enhanced provider. Its working root is
`sidecars/remote`, including `config/remote.toml` and any local worker settings.

Enhanced Shell receives the four aliases together. Only its implementation
interprets `target`. A local file request can return `original.v1` once,
after admission. The Hub consumes the saved invocation, including the exact
arguments, generation and call identity. Its base grant covers only file
operations. This preserves exact edit comparisons and existing-file overwrite
checks across a switch. A remote request or a command cannot acquire another
target through the reply.

When both Skill and enhanced Shell are selected, the supplied host plan
includes a link from `skill` to `remote` for `pal.declared-skills.v1`. A
custom plan must authorize this link explicitly to expose `pal.remote.setup`.
The declaration provides the manual, with no grant to inspect Shell state.
Detach withdraws the declaration. Attach and reload publish the current
package's copy. Confirm both manifests declare this service before changing
the host plan.

1. Use `manage_plugin` with name `remote`. Attach and detach are temporary.
   Enable and disable also update preference. Reload retires and replaces
   the installed generation. The resident PID stays the same.
2. The native management transaction checks the generation and dispatches
   the idle probe via Portal to the current attachment. Active sessions,
   unacknowledged work or an inconclusive probe prevent retirement.
3. Execution checks the packaged group against the frozen surface.
   The facet validates the actual handlers. On explicit detach the original
   base routes return as a group. Attach publishes the enhanced group.
   Rejection before withdrawal preserves the incumbent. A failed load after
   committed withdrawal leaves calls unavailable until reconciliation.
4. A worker crash never selects the basic provider. Inspect the fault and
   explicitly attach or reload after repair. Only explicit detachment releases
   the group to the base provider. Never replay an ambiguous call.

The installed protocol uses `src/include/pal_native/sidecar.def` for
Describe, ProbeIdle, concurrent invocations and acknowledgements. The older
`plugin_service.def` driver remains a separate transport and lifecycle test.
See the [shared protocol](native_sidecar_migration.md#portal-transport) for
receipt matching, launch policy and limits.

## Focused checks

Run `native_plugin_switch_driver` with the host JSON and optionally the
independently generated Shell JSON. It checks the typed protocol over loopback
and a private child process, including a lost reply. Run
`scripts/native/spec/check_plugin_switch.py` with the pinned Jacquard checkout,
TLC jar and an isolated output directory. The safety model bounds issuance at
four transactions. Its mutants cover stale tickets, wrong responders, incorrect
restore, busy publication and publication on rejection. Authorization, handler
ownership and the accuracy of the busy probe require integration tests.

## Manager ownership and recovery

The resident owns the direct Portal child and its libuv exit receipt.
Each LSP, MCP or Bunshin provider owns the corresponding Manager and
its private IPC. Manager health and RPCs stay local to that provider.
The Hub qualifies routes by attachment identity. A PID grants no authority.
The Hub withdraws a lost service and keeps the failure available through
`inspect_plugin`. Repair the device and run `attach` or `reload`. The Hub
leaves a failed attachment isolated until that explicit request. It never
replays an ambiguous invocation. Other devices and the recovery socket
remain available.

`PluginServicePhase` and `PluginServiceSafety` check the lifecycle and
generation bounds. The native driver also checks failed launch, stale
handshake, fragmented replies, cancellation, expiry and child exit.
`tests/test_native_manager_process.py` verifies child ownership and recovery
with real disposable Managers. Its LSP test exercises two successive crashes.

## Installed checks on Linux

Set `PAL_NATIVE_RELEASE_TEST_PREFIX` to the private bundle installation,
`PAL_NATIVE_MODEL_BUILD` to the Release build, `PAL_NATIVE_CATALOGUE_LEGACY_ROOT`
to the pinned legacy checkout and `PAL_TEST_SHELL_PACKAGE` to the unpacked
candidate package's host directory. Export `PAL_TEST_SHELL_NATIVE=1`.
Run `python -m pytest -q tests/test_native_shell_switch.py tests/test_native_manager_process.py`.
The fixture creates its own root, copies the package and uses a loopback
model. It covers session-busy refusal, local file evidence across both
switch directions, active and disabled startup, worker replacement and
a damaged surface. It does not contact configured remote workers.

Run `python -m scripts.native.live.benchmark_plugin_switch --count 35`
and repeat with `--steady`. Both measure 175 turns after five warmup
turns. The control keeps the enhanced provider attached. The operation
mix and history bytes differ. RSS includes accumulated conversation state.
The timing includes loopback HTTP and settlement.

Set `PAL_USB_MEMCHECK` to a fresh evidence directory for the normal
switch test. Inspect `resident.log` and `evidence.json`. Check that no
interpreter was mapped into the resident. A separate dependency probe
applies only if the embedded comparison host loaded Pydantic.

### Previous embedded host baseline, Linux Release, 2026-12-20

A local run with Python 3.13 and Shell 0.9.3 measured the following
loopback round trips in milliseconds. These are observations on one host,
not service-level targets.

| Operation | Median | P95 |
| --- | ---: | ---: |
| Enhanced, steady control | 5.64 | 6.84 |
| Enhanced, first call after reload | 20.22 | 23.20 |
| Explicit detach | 10.14 | 11.28 |
| Basic | 8.39 | 9.64 |
| Attach | 77.64 | 84.39 |
| Reload | 83.75 | 94.14 |

After warmup the switch run went from 100412 to 134636 KiB RSS and
66 to 66 open descriptors. The control went from 95252 to 112768 KiB
and 67 to 66 descriptors. These samples do not establish an RSS bound.

The native service driver freed all parent allocations. The installed
resident closed every nonstandard descriptor but failed strict Memcheck
with three 80-byte definite losses and one 1104-byte possible loss.
All four matched allocation traces in a separate Pydantic-only process
using the same extension binary. Keep this failure visible when evaluating
a release.

### Portal host, Linux Release, 2026-12-20

The installed x86-64 candidate on a Ryzen 5 7640HS used the same Shell
version, loopback request pattern and cycle counts as the embedded host.
The direct tool list remained unchanged throughout each run.

| Operation | Median, ms | P95, ms |
| --- | ---: | ---: |
| Enhanced, steady control | 4.99 | 6.81 |
| Enhanced, first call after reload | 19.10 | 20.38 |
| Explicit detach | 54.63 | 56.78 |
| Basic | 7.44 | 9.03 |
| Attach | 320.42 | 325.04 |
| Reload | 370.90 | 382.35 |

Steady calls were slightly quicker in this sample. Attach and reload
now pay for a fresh plugin process, imports, worker startup and contract
checks. Reload took about 4.4 times as long as on the earlier host. Keep
the provider attached for normal use. No resident restart is needed.
The steady run ended with 60,904 KiB resident RSS and 100,015 KiB total
tree PSS. The switch run ended with 61,680 KiB RSS and 98,571 KiB tree PSS.

For a longer lifecycle check, use `--count 167` with and without
`--steady`. Each run completed 835 measured turns in one conversation.
The switching run included 501 management operations and had three
processes at each sample. The resident held 67 descriptors from cycle 50
through cycle 167. Resident PSS rose from 30,096 to 108,238 KiB with
switches and from 21,920 to 114,041 KiB in the control. The histories
grow throughout both runs and contain different receipts. This experiment
does not establish a constant memory bound.

To isolate history growth, run `--count 170 --reset-every 5` with and
without `--steady`. This confirms a private `/reset` after warmup and every
25 turns. The benchmark checks that the first request after each reset has
no prior tool receipts and still has the same tool surface. Confirmations
are outside the timed calls. With 510 management operations over 850
measured turns, the switch run held 65 resident descriptors at every
checkpoint. From cycle 25 to the end, resident RSS went from 47.3 to
48.1 MiB with switches and from 46.5 to 47.1 MiB in the control. In the
long unbroken conversations above, final RSS was 124.7 and 123.8 MiB.
These runs were for lifecycle checks only. Other local tests ran
concurrently, which changes the attribution of shared pages in PSS.

### Portal and full roster measurements

Run the Release `native_sidecar_driver` with the installed interpreter,
the native directory, `tests/isolated_demo/developer/sidecar_fixture.py`
and `--benchmark`. An invocation goes to the Python echo fixture and
returns through Portal. The driver checks serial numbers and payloads
after timing each batch. Each row has 200 batches after ten warmups.

| Value bytes | Concurrent calls | Batch P50, µs | Batch P95, µs | Calls/s |
| ---: | ---: | ---: | ---: | ---: |
| 1,024 | 1 | 47.39 | 51.23 | 20,766 |
| 1,024 | 16 | 388.42 | 450.20 | 39,946 |
| 65,536 | 1 | 271.72 | 322.33 | 3,652 |
| 65,536 | 16 | 3,792.10 | 4,183.04 | 4,143 |

Set `PAL_USB_METRICS` to a new directory for the
[installed daily roster](native_sidecar_migration.md#reproduce-the-installed-checks-on-linux).
The full fixture measured 23 processes at readiness and 27 after the
tool turn. The first start used 53.6 MiB resident RSS, 41.0 MiB resident
PSS and 940.0 MiB tree PSS after the turn. The corresponding restart
values were 53.7, 41.0 and 935.2 MiB. PSS apportions shared pages between
processes. Moving the interpreter out of the resident still leaves a
substantial cost for simultaneously running Python providers and managers.

### Comparing with the frozen Python runtime

For the independent dialogue baseline, set the three variables for the
installed prefix, Release build and pinned checkout from the focused checks.
Set `PAL_NATIVE_DIALOGUE_BENCHMARK=1` and run
`python -m pytest -q tests/isolated_demo/developer/test_native_dialogue_legacy_oracle.py -k benchmark`.
Use the installed case to compare both complete hosts. The other two native
cases exercise smaller dialogue harnesses. In the installed case the 100
timed turns after four warmups had terminal P50/P95 of 212.90/397.82 ms
for Python and 3.12/5.71 ms for the native host. The direct tool counts
were 19 and 20, and first request bodies were 60,621 and 52,172 bytes.
The installed tool list replaces `read_tool` with `man_tool` and includes
`read_result_snapshot`. The other 18 names agree. This measures a synthetic local model. Provider latency and real model
throughput remain unmeasured.

For the read-file comparison use the installed candidate's interpreter and
select the installed executable in a subshell.

```sh
(
    unset PAL_NATIVE_MODEL_BUILD
    export PYTHONPATH="$PAL_NATIVE_RELEASE_TEST_PREFIX/lib/pal-native"
    "$PAL_NATIVE_RELEASE_TEST_PREFIX/bin/python" scripts/native/live/benchmark_runtime.py \
        --workload read-file --memory-tools --no-builtins
)
```

The fixture checks both public receipts and preserves
the original histories. The legacy read reports `applied` while the current
read reports `none`. Only the first native receipt includes the pinned
`edit_file` and `write_file` hints. A changed body, call identity, effect or
hint set fails the check.

## Resident instruction footprint on Linux

On December 20, 2026, two private x86-64 Release installations were given
the same seeded Skill and a local model. The second root came from the
offline migration of the first root, before either accepted a turn.
Each process started cold, read `demo.guide`, verified the returned manual
and shut down cleanly. The earlier process mapped libpython. The Portal
resident had no such mapping.

| Resident measurement | Embedded host | Portal host |
| --- | ---: | ---: |
| ELF `.text` bytes (`size -A`) | 9,640,141 | 10,788,301 |
| Simulated instruction reads | 4,887,107,724 | 2,574,353,811 |
| Simulated L1 instruction misses | 27,483,138 | 287,709 |

The new binary contains more native code. Interpreter startup and execution
in a separate process are outside the Portal resident count. These measurements
cannot predict whole-tree CPU use or response time. Hardware counters were
unavailable on the test host. Cachegrind 3.24 used 32 KiB eight-way L1
caches and a 16 MiB sixteen-way last-level cache with 64-byte lines. It
profiled `pal-native run` only, including startup and shutdown. The input
fixture is in `tests/test_native_sidecar_cutover.py`.
