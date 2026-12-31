# Resident without embedded Python

## Cutover gates

The installed tool path uses an FF/libuv Plugin Hub in the native process.
The previous physical language image remains an explicit comparison fixture.
Checking the executable's ELF dependencies alone misses a runtime load. Inspect
resident mappings during a full installed run including Telegram, the enhanced
Shell, memory and Bunshin. Inspect child memory separately.

The first installed gate covers both residency modes, tool settlement,
reload, invalid arguments, child failure, native Checklist, management,
native file mutation and local subprocesses. File edits match the current file and require no preceding read.
The optional line_hint is one-based and cannot resolve duplicate matches.
The frozen Python schema comparison accounts for this field and the two
updated edit descriptions, then checks the full parameter schema. Failed edits retain the external writer's changes. Check these paths
with tests/test_native_sidecar_host.py using PAL_NATIVE_RELEASE_TEST_PREFIX.
Use PAL_USB_MEMCHECK to capture unsuppressed per-residency reports.

Keep the previous executable, interpreter, plugin versions and runtime snapshot
together. Give the new wheel and private native bundle a different prefix.
The cutover test takes `PAL_NATIVE_PREVIOUS_TEST_PREFIX` and
`PAL_NATIVE_RELEASE_TEST_PREFIX`. It runs the previous installation, migrates a
stopped fixture, runs the candidate, changes a Skill, restores a third root,
then verifies the Skill and conversation using the previous binaries.

### Reproduce the installed checks on Linux

Start at the repository root in the test environment. Select an isolated
candidate, a separately installed predecessor and the extracted `host/`
directory of the matching Shell package. The companion source directory
contains the Android, voice, desktop-avatar and OLED repositories. The
browser fixture needs an offline Playwright CLI and Chromium installation.
Use the frozen checkout at `27874658` for catalogue comparisons. Use fresh
directories for any Memcheck evidence.

For release testing, set `SHELL_ARCHIVE` to the original Shell package and
`COMPANION_ARCHIVES` to a directory containing exactly the Android Browser,
OLED Status, ST7789 Face, Android Companion and Voice Intercom packages.
The daily roster uses `pal package install` in a new runtime and checks all
six receipts, the installed versions and the Shell protocol before starting
the resident. Without `PAL_TEST_DAILY_PACKAGES` the development fixture
stages local sources and skips the public installation path. Physical
displays and phones are simulated in both runs.

```sh
export PAL_NATIVE_RELEASE_TEST_PREFIX="$CANDIDATE"
export PAL_NATIVE_PREVIOUS_TEST_PREFIX="$PREVIOUS"
export PAL_NATIVE_MODEL_BUILD="$PWD/build/native-release"
export PAL_NATIVE_CATALOGUE_LEGACY_ROOT="$FROZEN_CHECKOUT"
export PAL_TEST_SHELL_NATIVE=1
export PAL_TEST_SHELL_PACKAGE="$EXTRACTED_SHELL/host"
export PAL_TEST_PLUGIN_SOURCES="$COMPANION_SOURCES"
export PAL_TEST_BROWSER_ASSETS="$BROWSER_FIXTURE"
export PAL_TEST_DAILY_PACKAGES="$(printf '%s:' "$SHELL_ARCHIVE" "$COMPANION_ARCHIVES"/*.palpkg | sed 's/:$//')"
python -m pytest -q -rs tests/test_private_plugin_state.py \
  tests/test_native_sidecar_host.py tests/test_native_sidecar_consent.py \
  tests/test_native_sidecar_cutover.py tests/test_native_manager_process.py \
  tests/test_native_bunshin_role_reads.py tests/test_native_daily_plugins.py \
  tests/test_native_shell_switch.py tests/test_native_docker_relay.py \
  tests/test_native_browser_tools.py tests/test_native_mcp_tools.py \
  tests/test_native_lsp_tools.py
```

Inspect skipped cases for missing fixtures, bwrap, clangd or procfs. The
checks use local endpoints and generated identities. They never activate
the operator's installation. The [native and general model suites](../spec/README.md)
run separately. To check the Portal driver, configure the native tests with
`-DPAL_NATIVE_TEST_BWRAP=ON` and build `native_sidecar_driver` before running
`ctest --test-dir "$PAL_NATIVE_MODEL_BUILD" -R 'native_sidecar_.*test'`.

### Inspect the installed resident with Memcheck

With the same environment and an unused output directory, run the following
five workloads. Each launch invokes the installed executable directly.

```sh
reports="$(mktemp -d)"
PAL_USB_MEMCHECK="$reports" python -m pytest -q -rs \
  tests/test_native_sidecar_host.py::test_installed_plugin_attaches_with_frozen_surface_and_no_python \
  tests/test_native_daily_plugins.py::test_installed_complete_daily_roster
PAL_USB_MEMCHECK="$reports/switch" python -m pytest -q -rs \
  'tests/test_native_shell_switch.py::test_execution_provider_switch[normal]'
grep -E 'FILE DESCRIPTORS|lost:|still reachable:|ERROR SUMMARY' "$reports"/*/resident.log
```

Compare each `evidence.json` image list with the installation. On Linux
x86-64 on December 20, 2026, Valgrind 3.24 reported zero memory errors,
zero definite, indirect and possible loss, zero suppressions and three
standard descriptors at exit in all five cases. No resident mapped
libpython. The reachable allocations had stacks in the time zone library,
Lease root registry and dynamic loader.

| Workload | Reachable bytes at exit |
| --- | ---: |
| Resident plugin | 4,304 |
| On-demand plugin | 4,304 |
| Shell switch | 4,304 |
| Full roster, first start | 2,296 |
| Full roster, restart | 2,296 |

The three standalone service, switch and sidecar driver parents also
closed their nonstandard descriptors and had no losses. The sidecar
driver retained 200 reachable bytes. Preserve per-PID logs when using
`--track-fds=yes`. The deliberate `UV_ENOENT` case in the service driver
produced nine descriptor warnings in the failed pre-exec child. A separate
libuv-only `uv_spawn` of the same nonexistent file reproduced all nine.
These diagnostics are limited to the tested processes. They give no
leak measurements for separate interpreters after a successful exec.

## Dock and the Plugin Hub

[Dock](../src/include/dock/protocol.hpp) describes software devices with
Portal typed RPC. The management interface covers handshake, description,
idle probe, drain and shutdown. A device may implement several
[Pal interfaces](../src/include/pal_native/interfaces/) over the same stream.
A method in the catalogue defines a codec. The Hub separately checks the
manifest, identity, live description and grants before publishing routes.

Keep device-specific state, execution deadlines, presentation and business
effects with the provider. The Hub owns process handles, attachment IDs,
transfer credits, lifecycle deadlines and cleanup. Execution sees a published route
and a receipt. A receipt only confirms its own operation. A user can request
reload in one call even though replacement involves multiple lifecycle steps.
A voluntary change can report busy. The host keeps an inventory entry for a
failed device, withdraws its routes and reaps its process. Inspect the cause
and explicitly attach or reload the repaired plugin. Closing the Hub cancels
unpublished children and drains its outstanding tickets.

Cold start publishes the recovery socket independently of optional devices.
Identity handshake, contract validation, service start and registration
have separate failure points. Registration follows successful startup.
A refused channel open retires only its own ticket. A working sibling keeps
the shared process. A lost connection isolates that generation. Endpoint
reload advances via owner-loop receipts, so local control stays available.
An invalid optional declaration remains visible for repair. Loss of the
required recovery socket still fails startup.

Pal builds from the pinned [distribution](../src/include/dock/source.json).
A separate checkout is only needed to update the pin. After committing a
change in Dock, run the following from the Pal root and review the diff.

```sh
python scripts/native/sync_dock.py --from-repo ../dock
python scripts/native/sync_dock.py --check
```

The Jacquard emitter and the C++ host consume the same pinned relation.
Run the PluginService and PluginSwitch checks in
`scripts/native/spec/check_plugin_switch.py` together with the installed
sidecar regressions when updating that relation.

## Portal transport

[`sidecar.def`](../src/include/pal_native/sidecar.def) is shared by C++ callers and the Python plugin extension.
The inherited stream carries Portal typed RPC frames. Frame size is limited
to 2 MiB. The first request is a Handshake with the expected provider ID.
Every request has a nonzero attachment, an increasing nonzero serial and a
bounded payload. A reply echoes the identity pair and carries acceptance
and a bounded body. Acceptance describes the protocol operation. It cannot
stand in for an execution effect. Serial numbers are local to a connection.

The sender admits at most 32 requests, reserving four slots for control and
settlement. Out-of-order replies are matched by identity and method.
The provider owns tool timeouts, including execution after approval. Invoke
and approval resume have no resident deadline. Explicit cancellation remains
available. Human decisions use a nullable Unix deadline. A null deadline waits
for an answer or cancellation while the original turn and attachment are live.
Explicit deadlines constrain settlement even if delivery is delayed. The extra
transport grace for a dated card cannot extend its validity. Other lifecycle
and control RPCs retain their own deadlines. A timed-out
correlated request fails only its callback. Unsent frames are removed. Once
submission begins, the transport finishes the frame and retains its bounded
slot for up to 30 more seconds. A valid late reply releases the slot without
calling the original continuation. Exhausting that grace period, receiving an
invalid reply or losing the connection retires the transport. Each unresolved callback
gets its own submission evidence, including partial writes. Never retry
an uncertain call on a new attachment.

A delivery token has a separate lifetime. Commit retains it for ACK or abort.
A terminal callback releases its local reservation exactly once on the original
attachment, including on timeout or rejection. The outcome stays unconfirmed
without a positive receipt. A declared task failure leaves the device usable.
A malformed task response faults its attachment and the recovery socket stays
available. Observation offers must fit the 16 MiB body and 32 MiB JSON transfer
limits before a claim is queued. An in-flight offer holds its origin until
settlement.

Build `native_sidecar_driver` and `native_plugin_service_driver`, then run
`ctest --test-dir build/native-release -R '^native_(sidecar.*|plugin_service)_test$' --output-on-failure`.
Set the CMake option `PAL_NATIVE_TEST_BWRAP=ON` for the Linux sandbox probe.
It uses a disposable plugin, a system Python virtualenv and read-only code.
The independent process tests cover transport and delivery. They do not
exercise the resident's published routes.

## Device events and composite providers

The host grants capabilities independently. A reverse `PostEvent` and a peer
acquisition share the same Portal attachment and serial sequence. The device
owns its wake descriptor. It sends ordered chunks of at most 512 KiB. One
complete offer can be outstanding per attachment. The Hub bounds the total
fragment storage to 64 MiB and routes each claim by an opaque ticket. Two
devices may use identical claim strings. A malformed offer can retire its
sender without consuming the next device's credit.

| Declaration | Destination and receipt |
| --- | --- |
| `post_events: origin.v1` | A tool sends results against an opaque call origin. The resident admits a foreground insertion or a background turn. Each batch member retains its own output budget, snapshot and settlement. |
| `post_events: notice.v1` | A trusted device addresses a user notification. This version has no memory proposal payload. The channel owns presentation. Physical delivery settles independently of admission. |
| `post_events: notice.v2` | The granted workflow service sends ordinary notices and tagged memory proposals. Both sides must declare this version. Legacy three-field proposals are rejected. |
| `observations: true` | A subscriber consumes best-effort public runtime snapshots and events. This stream carries no private delivery authority. |

An offer accepted by the Hub still needs an explicit disposition. Only the
originating attachment can receive it. Lost replies leave effects unconfirmed.
After a hot withdrawal or during shutdown the Hub closes admission and sends `Configure` with
`op=withdraw_events` before draining the transport. A queued claim is refused.
An unsettled claim already passed to a consumer is uncertain. The producer
returns `withdrawn` after stopping its pump and settling any crossing offer.
Event-only devices participate in idle checks even when they expose no tool aliases.
After confirmed delivery, the background inbox records the public text, a file
reference or the card summary. Private routing, button tokens and file paths
stay out of the model text. Existing workflow results keep their original ID.
A matching active conversation can take the item at a round boundary. Otherwise
the next ordinary turn reads the inbox. A notification alone never starts a
model turn. The checkpoint ledger controls consumption. Replaying a known key
cannot replace its content or acknowledge another route.

A malformed row stays pending. Valid rows remain eligible for the next
checkpoint. If the auxiliary inbox cannot be read, the user turn continues
without its contents. The log reports storage errors and counts of malformed
rows without exposing payloads. A failed opening checkpoint never consumes
the corresponding results. The workflow adapter projects older Python
records using the stored JSON bytes and the current delivery status.

The workflow service posts a memory proposal as
`["memory_proposal", batch_id, candidates_json, source_json]` in the content
field of a notice. Deploy the workflow producer with the matching host.
The Hub verifies the producer grant, then Memory Review verifies the source
and batch. Only a confirmed task-card delivery publishes a selection binding.
A selection must match the physical origin, batch, token and input shape.
The review coordinator retains authority over the durable revision and commit.

A channel may also publish indirect tools when its host grant in
`config/native_tool_providers.json` includes `"channels":{"example":{"tools":true}}`.
Use the same provider identity, one `sidecar.json` and one entrypoint. The
declared tools require `tool_result_api: 3`. The channel retains its physical
streams and its provider process services tool calls as well. All endpoint
tickets must resolve to one live attachment. A single `manage_plugin` operation
withdraws or restores the tool table with the channel. An offline endpoint
cannot start a second copy through a tool call. An altered channel tool
contract needs coordinated host activation. See the two-endpoint exercise in
`tests/test_native_channel_management.py`.

Upgrade old `tasks`, `tool_observations` and `execution_surface` descriptors
before attachment. The Hub reserves a retired replacement's direct aliases
and leaves dependent services suspended. Use the
[group replacement procedure](native_plugin_switch.md) to switch back.
Community device packages can declare `[device]` with
`interfaces = ["observer.v1"]` or `interfaces = ["execution.v1"]` in
`plugin.toml`. The host checks the declared ports independent of order,
the dependency roster and the separate installation grant. Existing packages
without a device section retain the previous port-based discovery path.

The native host and Python observer adapters consume the same
[observer contract](../python/pal/plugins/observer_v1.json). Ordinary
observers declare no required ports. An emotion renderer declares
`requires_ports = ["emotion:emotion"]` and lists `"emotion"` exactly once
in `requires_plugins`. The observer interface provides no Channel port.
Rebuild the host and package the matching SDK when changing this file.

An unknown interface or a conflicting port declaration cannot claim an
unrelated service. The `workflows.background.v1` and `memory.maintenance.v1` device interfaces
require matching first-party roster entries and explicit host grants. An
ordinary event declaration cannot grant access to a model or memory store.

## Ownership at runtime

| Owner | Responsibility |
| --- | --- |
| Plugin Hub (`src/bootstrap/sidecar_host.cpp`) | Admit installed declarations, launch and retire children, validate live descriptions, hold generation reservations through settlement and revoke links. |
| Execution | Capture a route, authorize a call, enforce result budgets and pass the receipt back to the same generation. |
| Native services | Manage plugins, own local file edit evidence, dispatch basic Shell and Checklist, and serve the recovery socket. |
| Enhanced Shell | Use the same direct declarations, select the target, own workers, sessions and helper approval. |
| Channel | The resident owns endpoints and reply routing. Each physical provider owns its ingress, menu, attachments and presentation in its own process. |
| Observers | Rebuild a local projection from snapshots, clean up turns and handle overflow in a bounded mailbox. |
| Memory | Keep local review, recall, mutations and lifecycle under native ownership. Use provider-specific operations and a batch tokenizer via Portal. |
| Bunshin | Own Manager, jobs, roles and workflows. Access approved models and peer services through explicit grants. Role sandbox requirements still apply. |

The production entry uses `make_sidecar_ports`. A plugin can use Python, or
provide an executable named `sidecar` with `"launcher": "native"` in its host
settings. Both implement the same Portal methods. For Python the normal entry
is `sidecar.py`, or `channel_host.py` for physical channels. An operator can
select a named Python file via `entry`. A widget can use the supplied
[observer adapter](pal_core_events.md#community-observers-on-the-native-resident).
The Python launcher binds the installed `pal` package before putting the
attachment's directory ahead of interpreter-wide packages. This keeps the
selected SDK and lets a newly attached package replace a same-named stale
wheel. No plugin imports the resident extension to obtain its permissions.

## Storage audit

| Current reader | Destination |
| --- | --- |
| Skill and candidate delivery | Private Skill database for behavior_skills and candidate state |
| Proactive scheduler | Private definitions and runs with prior job identities |
| Web search | Private provider data and narrow active-selection setting |
| Artifact and cold restore | Private records, representations and hot states with a recoverable reference proof for checkpoint restore |
| Channel adapter | Host-projected authorized endpoint record with provider-private files |
| Memory provider | Generation storage and reviewed migration from legacy memory tables |
| Bunshin Manager | Own jobs and workflow store, host-authorized model requests and Skill declarations |
| Plugin service guards | Native host grant and preference admission |

No plugin may receive the shared resident database merely to check enablement.
Rehearse migration and rollback on isolated snapshots before changing any
production installation. Old plugin ABI packages require a rebuild.

## Attachment cutover

A host-selected plugin receives a private working directory under
`sidecars/<id>`. The process owns its Python SDK, decorators, manager and
all published tools. There is no cross-provider import of implementation
classes. The cold declaration is `sidecar.json`, generated for first-party
tools by `scripts/render_plugin_contracts.py` with the installed interpreter
and native codecs on the import path. Use `scripts/render_sidecar_declarations.py`
for the host-owned `native_core.json`. Run both with `--check` for drift. Live Describe
must agree with the cold contract before dispatch. A dynamic projection may
add indirect aliases only. Projection revision handles are independent of
attachment IDs. A declined refresh leaves the previous revision in use.
Even an on-demand process must supply a projection at attach and reproduce
the published revisions when waking from idle. Keep projection building free
of notifications. The Hub refuses events from a candidate until its membership
is committed. A negative admission receipt leaves the event with its producer.

At startup, a missing, unreadable or invalid `sidecar.json` on an ordinary
community plugin leaves it detached. The Hub logs the plugin ID and reason,
retains the management entry and suspends required dependents. It starts no
process for the rejected declaration. Optional peer links stay unavailable
until both peers are mounted. Repair the file and use
`manage_plugin(name=..., operation="attach")` to recheck the declaration and
peer grants without restarting Pal. This does not relax host configuration,
roster, built-in or Execution replacement checks.

A well-formed declaration can still conflict with a reserved tool name, a
canonical route, a slash command or alias, an interaction key, or an action.
The Hub checks these together before retiring a working plugin for reload.
A static refusal preserves its routes and generation. Inspect `load_error` for
the rejected owner and `blocked_by` for dependents. If two optional peers
claim the same route at boot, fix the collision on disk before reattaching
either device. A live attach cannot take an existing route. An unsuccessful
reload can leave the old instance detached, so check the reported effect and
membership before retrying. See [catalogue admission](../src/bootstrap/README.md#current-installed-composition).

The host file `config/native_tool_providers.json` has this form for a small
isolated installation with an optional peer service.

```json
{
  "protocol": "pal.sidecar.v1",
  "management": true,
  "execution": true,
  "providers": {
    "skill": {"residency": "on_demand", "idle_timeout_seconds": 300},
    "mcp": {"residency": "resident"},
    "artifact": {}
  },
  "links": [
    {"consumer": "mcp", "provider": "artifact", "service": "artifact.read.v1"}
  ]
}
```

`providers` binds builtin or installed community packages. `channels` is a
separate map for physical providers. The endpoint registry still controls
which channels are enabled. `pal.plugins.layout.roster` is the reference for
the first-party bindings. Preserve each installation's grants during edits.
The file uses an operator-selected provider ID, never an arbitrary Python
import expression.

The two packages must declare the same versioned service under `consumes`
and `provides`. Neither declaration grants access. Each link requires a host
grant matching all three fields. On Unix, fd 3 carries the Portal stream.
A separate private datagram socket on fd 4 transfers one descriptor via
SCM_RIGHTS. Each endpoint checks its attachment and the unique link number.
A provider receives its endpoint before the consumer does. Peers exchange
bounded Portal frames directly, with a 16 MiB reassembly limit. On retirement
the owner calls shutdown on the retained socket. Publication of a replacement
gets a fresh link and the old handle cannot invoke the new provider.

For a service needed only on demand the consumer's settings can instead
contain `"on_request": {"artifact.image.v1": "artifact"}`. The Acquire
request identifies the service. The Hub selects the configured provider
and binds a link for the active attachments. A channel owner uses the
qualified provider ID, for example `channel.android_companion`. Peer data
stays off the resident's control stream.

Tests in `tests/test_native_sidecar_host.py` exercise absence of a grant,
transfer of 2,150,656 bytes, revocation, replacement and the same RPC under
Linux bwrap. The installed MCP tests cover live additions, withdrawal,
quarantine, immutable direct descriptions and post-reload attachment reads.
The installed LSP tests check that clangd and the plugin-owned manager exit.

### Bunshin Manager reads

Each role binds its private runtime root's `pal.sock` as the Manager's
channel. Rebuilding a role root checks the old `role.sock` binding too.
The Manager refuses reuse while either socket is serving and removes a stale
socket only on connection refusal. These sockets are separate from the
Manager's shared role IPC endpoint under `data/bunshin-role/`.

The Bunshin attachment gives its Manager a single private Unix stream at
startup. The Manager awaits Skill content, the optional Skill catalogue and
Web Search through that stream. The attachment resolves each operation to a
declared Portal service. The Hub still owns grants and peer links.

Requests and replies use length-prefixed sidecar frames. The Manager assigns
increasing IDs before yielding its event loop. Up to 16 reads may run at once
and replies may arrive out of order. Cancelling a caller reserves its ID until
the matching reply arrives or the stream closes. A malformed sequence or a
disconnect ends the connection and settles outstanding work without replay.
An individual provider failure only affects its own request.

Upgrade the attachment and Manager together. Run
`tests/test_native_bunshin_role_reads.py` to check parallel long reads across
processes, cancellation, saturation, peer exit and malformed frames. Set
`PAL_NATIVE_RELEASE_TEST_PREFIX` and `PAL_NATIVE_CATALOGUE_LEGACY_ROOT` for
the installed workflow and Memory checks.

## Residency and isolation

A regular tool provider defaults to `on_demand`. It can start on first use and
stop after `idle_timeout_seconds` (default 300, range 1–86400). In-flight
receipts, provider work and active sessions must settle before idle retirement.
A request during eviction belongs to the next attachment. Continuous services,
observers, task owners and deadline producers require `resident`. Explicitly
selecting `on_demand` for one of these is a configuration error.

Each provider defaults to `"sandbox": "off"`. Unsandboxed processes can have
the OS permissions of the launching user. Use `"sandbox": "platform"` for
isolation. Linux uses bwrap with read-only code and a writable private store.
The sandbox's network requires an explicit `"network": true` grant.
macOS additionally requires a local digest-pinned `docker_image`. Install the
matching Linux SDK in that image. A missing isolation backend fails launch.
The plugin cannot change this policy through Describe, input arguments or
an event. A delegated role's own mandatory restrictions remain in effect.

Run `python scripts/native/check_sidecar_docker.py` to exercise the relay over
local pipes. On a Mac with Docker Desktop pass `--image <repository>@sha256:<digest>`
to check the local image, mount modes, network policy and descriptor relay.
Local protocol tests give no evidence of real Docker Desktop isolation.

## Offline database preparation

Choose a **stopped offline copy** with a complete configuration and databases.
Keep the original snapshot, its keys, its binaries and all installed packages.
Use a private destination parent with space for separate complete copies.
Both commands run under the **candidate** installation's interpreter.

```sh
"$CANDIDATE/bin/python" -I -m pal.plugins.migration \
  --runtime-root "$STOPPED_COPY" --candidate-root "$NEW_ROOT"
# Stop the isolated candidate after verifying it. Restore to a fresh path.
"$CANDIDATE/bin/python" -I -m pal.plugins.migration \
  --runtime-root "$NEW_ROOT" --candidate-root "$RETURN_ROOT" --rollback
```

* Migration takes the runtime lease and checks the Bunshin runtime. A staged
  copy is published after integrity checks. It never starts a service.
  Both destinations must be absent and outside their source trees.
* Supply `--host-plan <reviewed-json>` on the forward pass for a custom
  assignment. Automatic conversion rejects ambiguous old modules. A role
  needs an explicit `role_models` object. Its `endpoints` list selects enabled
  HTTP endpoints and `environment` names only their required variables. Check
  `role_model_access` in the result. Merely migrating job records grants
  no model access. The rollback uses the original provider plan.
* Rehearse the entire grant with the credentials available to the service.
  A failed grant aborts that attachment. Diagnostics identify the zero-based
  row and stage without logging keys, headers or model input. An endpoint
  can remain in the main catalogue without being granted to background jobs.
* The Manager gets a keyless projection. Known public API origins can be
  used to validate the model strategy, including scoped instructions, token
  counts and native compaction. Custom gateway addresses stay with the
  authority. The role stores only the local entry and uses its Unix socket
  and per-attempt token for transport. Test both a counted request and a
  scoped request with `tests/test_native_bunshin_role_model_front.py`.
* The split exports Skill, Artifact, Web Search and Proactive records from a
  consistent snapshot. The host retains a baseline to detect conflicting
  edits on return. The copy also transfers declared owner trees, remaps
  artifact and local socket paths, and reseals role checkpoints. Review
  `_TREES` and `_channel_trees` in `pal.plugins.migration` for the transfer
  list. Back up custom stores separately and verify their owner's migration.
  The lower-level `pal.plugins.private_state` utility handles the database
  portion alone.
* Shell transfers its local session high-water mark, target configuration,
  dedicated `remote/` directory, capability observations and settled file
  evidence into `sidecars/remote`. Inspect `SHELL_TREES` before transfer.
  Confirm that only Shell assets are in `remote/`. The transfer verifies
  the local client identity, rebinds the default local worker socket, and
  reseals file evidence with the destination owner's key in either direction.
  A returned copy includes the updated session sequence. No process, active
  session or socket is resumed. Resolve pending, live or uncertain file work
  first. Review `shell_checkpoints` in the receipt.
  Use a short destination path for Unix sockets. Local sockets pointing
  outside the source require an explicit rebind in the stopped copy. Review
  external credentials and SSH paths separately. The transfer never reads
  them or changes socket paths on other machines.
* Install matching community and channel packages in the target copy.
  Verify attachment receipts, conversation restore, model grants and the
  private stores. Use the predecessor binaries for the returned copy.
  Reconcile any baseline conflict explicitly. See
  `tests/test_native_sidecar_cutover.py` and `tests/test_private_plugin_state.py`.
