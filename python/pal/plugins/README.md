# plugins

## Installed Portal plugins

For `pal-native run`, start with the [configuration and migration guide](../../../docs/native_sidecar_migration.md).
`layout.py` builds the host plan. `migration.py` prepares an offline copy.
The native Hub reads `sidecar.json` before launching a child. In a Python
child, `sidecar.py` supplies the protocol, `tool_sidecar.py` adapts decorated
tools, and `peers.py` handles explicitly granted service streams. The plugin
owns all of its imports and teardown. Reload creates a new process. Importing
an implementation into the resident bypasses this boundary.

`observer_sidecar.run` starts a detachable observer with a private scope.
Optionally supply an explicit tuple of `inspections` and a hardware-free
`prototype` callable for `--describe`. Only read-only indirect introspection
actions are eligible. The live handlers bind to the published ModuleHandle's
provider. Its event mailbox, renderer and tool bindings retire together.
See `plugins/st7789_face/portal_host.py` and the [events guide](../../../docs/pal_core_events.md).
For channel packages use `pal.channel.sidecar.run` and a separate
`channel_host.py` entrypoint.

## Python host and comparison fixtures

The remaining notes cover the Python registry, shared decorators and
physical language compatibility fixtures. Production host grants and
activation follow the Portal guide above.

Owns:
- plugin package namespace
- plugin host and bundle discovery
- plugin truth for third-party bundles
- built-in and third-party plugin loading boundaries
- plugin registries and first-party plugin implementations

Does not own:
- memory semantics
- execution governance
- runtime orchestration

Exposes:
- `PluginHost`
- `PluginBundleRepository`
- `L3PluginRegistry`
- built-in L3 plugin bundles

Native bootstrap binds the fixed plugin data contract (ABI 1) before
provisioning and creates one FF storage owner after the database is
available. The actual PluginHost consumes detached plugin bundle records
and the two plugin preference namespaces through that owner, without
Peewee or a second preference connection. Discovery refresh and each
metadata mutation have one SQLite transaction and an explicit outcome;
opaque configuration stays local. The storage port does not load code,
authorize a plugin, or decide lifecycle transitions. The existing plugin
lifecycle and extension callbacks remain separate. The owner stays alive
through resident shutdown and is released after the other consumers
have joined. Explicit portable composition and offline package operations
retain the old storage adapters.

The Native plugin-data binding also requires dependency planner ABI 1.
The same pure C++ graph contract serves the actual PluginHost startup/
withdrawal order, transitive dependent closure and missing manifest/port
checks, and the independent cold roster. The Host supplies detached
manifest declarations and exact attached-or-cleanup-owned membership
facts. The graph does not own or invoke extension code, grant a mount,
or infer service availability. It preserves declared dependency order,
stable root order and cycle failures; detached intermediates are still
traversed for attached-only dependent queries. The portable owner retains
the original algorithm for independent comparison. Payload loading,
generation callbacks and physical lifecycle receipt coordination remain
separate ownership work.

Selected Native scopes also require registration ABI 1 and own their
registration phase through a distinct Portal-bound Jacquard owner.
Claim/publish/commit, retire/abandon, withdraw/retry and close use actual
module registry ownership guards. The extension scope supplies the
exact handle ownership fact and invokes its existing cleanup callbacks;
it does not compute or retain a second registration phase. The portable
reducer remains the independently verified relation. Native structural
and guarded business proof can be rerun with
`scripts/native/spec/check_plugin_registration.py` and the
`native_plugin_registration_driver` target.

The selected Host additionally requires membership ABI 1. One Native
roster owns each plugin name's retained generation or pre-generation
rollback debt, exact non-reused ticket, generation number and insertion
order. Python generation and rollback mappings are read-only borrowed
projections of opaque handle/scope/record bindings. A release must carry
the exact ticket and joined cleanup guard; a closed scope is required
when a scope exists. Missing conversion receipts reconcile only that
attempt's token; unconfirmed ownership retains the binding and refuses
further membership operations. The extension callbacks themselves remain
Python-owned. The `check_plugin_membership.py` native formal checker
covers the generated relation and bounded ticket/cleanup guards.

Each retained generation also owns a distinct Native logical-cleanup
phase (ABI 1) and its latest cleanup failure evidence. The Host
observes this owner rather than mutable Python cleanup flags. Entry
withdrawal and physical callbacks remain the existing boundary; a
successful exact membership release seals the old value into an
immutable terminal receipt. An old package-removal checkpoint can
still observe whether that generation entered irreversible unload,
without retaining a live roster slot or affecting a replacement.
The generated cleanup relation is checked by
`check_plugin_cleanup.py`.

Native Host attachment also requires attach continuation ABI 1. Native
owns the active attempt identity, dependency and restoration positions,
exact next observation/callback, and aggregate terminal result. The
Python adapter reads the requested declaration facts and executes only
the indicated existing extension or persistence callback. It returns
that callback's exact typed receipt; it does not maintain a second
recursion guard or decide the next continuation. A stale receipt cannot
advance another attempt. Missing conversion receipts reconcile by exact
correlation or ticket/sequence observation, never by rerunning a physical
callback. The generated phase and bounded ordering/receipt guards are
checked by `check_plugin_attach.py`; the independent native driver also
exercises multiple dependencies and restorations.

Startup, cascading detach and shutdown use the Native lifecycle batch
contract (ABI 1). The owner constructs the ordered plan from the same
manifest graph and retained generation facts, and owns the exact next
probe, attach, suspension write, cleanup or final empty-roster check.
Ordinary startup records a plugin's own failure and continues the
remaining declarations, while detach and shutdown stop at the first
refused cleanup without releasing its dependencies. The shared
`ExactContinuation` adapter reconciles only exact missing receipts for
both attach and batch owners. The generated phase plus bounded ordering,
receipt, abort and failure guards are checked by `check_plugin_batch.py`.

The selected Host also binds management ABI 1 for the actual attach,
reload, enable and disable operations. The native owner decides
admission from detached record/generation/removal facts and retains
the exact enable preference snapshot, detach/attach continuation,
rollback and commit outcome. The adapter executes only the specified
existing effects and formats the terminal data. A refused detach
preserves its exact returned callback result, while failed or thrown
attachment restores the prior enable preference and retains the
original failure. An unconfirmed preference-write continuation cannot
be abandoned as though it had settled; new management admission and
clean Host shutdown refuse with that transaction retained.
`check_plugin_management.py` verifies the generated phase and bounded
cleanup/preference/receipt guards.

The selected actual per-generation detach path also requires Native
retirement ABI 1. Its continuation pins the exact membership ticket
and opaque binding before every effect. Preflight and publication
withdrawal are reversible; refusal requests the existing background
resume and attached diagnostic. Once the logical cleanup commit
settles, only cleanup, retained debt or exact final release is
permitted. Generation and pre-generation rollback debt remain distinct.
Unknown effect receipts retain the attempt rather than replaying
callbacks or mutating a newer binding. The adapter performs existing
physical callbacks and record writes. `check_plugin_retirement.py`
checks the generated phase and bounded cleanup/order/receipt model.

Every selected Native PluginScope also owns its deferred cleanup stack
through scope cleanup ABI 1. The original callback values and already
created Python futures remain opaque bindings. Native owns LIFO order,
the non-reused callback ticket and exact attempt sequence, invocation
versus pending-future observation, completion and retry. A running
future is observed, not re-invoked; earlier dependencies remain until
the exact head's successful joined receipt. Missing receipts reconcile
by exact token/claim/settlement observation and unknown receipts refuse
further cleanup. The old `cleanups` attribute is a read-only
inspection sequence on Native scopes. New declaration still uses
`scope.defer`. `check_plugin_scope_cleanup.py` verifies the generated
phase and bounded LIFO/receipt safety.

The selected Host uses a Native scope rollback continuation (ABI 1)
for both failed staged attachment and committed generation retirement.
It consumes the actual registration phase, orders revocation,
unmount, surface withdrawal, exact unregister and withdrawal
settlement before the cleanup stack. Import cleanup follows only
successful cleanup, then the exact Registration owner can close.
The same continuation handles an absent scope without fabricating
registration ownership. Callback errors retain their original
failure boundaries; unknown receipts retain the exact attempt.
`check_plugin_scope_rollback.py` checks the generated effect order
and bounded receipt guards.

Native plugin attachment/publication (ABI 1) uses one exact
continuation for loading, constructing the scope, starting the extension,
registering, publishing and committing the generation. Existing language
factory and extension callbacks still perform their physical effects;
the generated Native relation selects the next effect, checks each
receipt and owns rollback and failure-publication decisions. After the
generation claim, every publication effect is bound to the exact
membership ticket. Rollback can retain an unpublished scope or an exact
generation for cleanup retry, or release a clean generation. Unknown
receipts pin the captured language payloads and fail closed rather than
replaying the effect. `check_plugin_publication.py` verifies the generated
relation and bounded publication/rollback receipt properties.

Plugin naming rules:
- Plugin authors declare clear source names through `path_module_id`, `module_id`, `family`, and `action_name`.
- Keep `path_module_id` and `family` short, stable, and reusable across plugins.
- Reuse shared abbreviations such as `mgmt` and `disc` instead of inventing plugin-local variants.
- Keep `action_name` descriptive; the compiler owns canonical path abbreviation.
- Do not handcraft abbreviated canonical paths in plugins. New high-frequency abbreviations must be added centrally in the compiler.

Tool failures are authored by the plugin's execution boundary. Return concise
`llm_text` with the root cause and supply the existing effect receipt, retry
directive and either a result-specific `recovery_hint` or a usable action with a reason.
Raw `FacetToolOutcome` providers put the instruction in `model_metadata["recovery"]`.
Execution folds it into the error after clipping the output. Suggestions must
survive scope and schema checks. If none remain and the instruction is absent,
the host records a contract violation and preserves the operation receipt. `ToolExecutionError` and
`ToolRejectedError` carry owner-authored public reasons; chained exceptions are
retained in service logs. Do not embed traceback reports in public messages.
Use `exception_reason` for local exceptions, `diagnostic_reason` for external
failure text, and `render_diagnostic_record_for_llm` for diagnostic records.
Keep command output, file content and other successful business data intact.
MCP adapters follow the same rule, marking effects unknown when the server
does not supply a trustworthy receipt. Human control replies use the same
cause and include recovery only when the user needs to act.

Plugins can observe resident state through `scope.subscribe_core_events(...)`.
Subscriptions become active on publication and close with the plugin generation.
See [Core system observations](../../../docs/pal_core_events.md) for the bounded
mailbox, snapshot and worker cleanup contract.

Community tool providers in `isolated_modules` run one invocation per worker
at a time. The timeout includes queueing. The resident keeps later calls
locally until the previous worker reply arrives. The worker checks the same
monotonic deadline before calling the handler. An expired call known to have
never started returns `not_started / safe`. If the request may have reached
the handler, a timeout or disconnect returns `unknown / reconcile_first`.
Check the external effect before retrying. The resident aborts any delivery
handle in a late reply. That cleanup cannot undo effects already applied by
the handler.

Channel providers are plugin contributions. PluginHost owns their generations,
cleanup retries and import eviction; resident ChannelRuntime owns endpoint hubs
and queued delivery across generation replacement. See the
[channel plugin contract](../channel/README.md). Legacy runtime-root
`channel/providers/*/provider.toml` packages are adapted without moving their
files or endpoint data. Manage them with the same plugin tools as other bundles.

Plugin lifecycle:
- Source builtin manifests live in `python/pal/plugins_builtin/`. Provisioning syncs
  manifests into `<runtime_root>/plugins/_builtin/`; implementations still load
  from the installed Pal package. Editing a copied manifest does not update code.
- New community bundles use `<runtime_root>/plugins/community/<plugin_id>/plugin.toml`.
  `build_plugin(context)` constructs an instance without starting resources;
  `start(scope)` acquires resources and returns a `ModuleHandle`.
- `rescan_plugins` discovers metadata. Attach loads an enabled detached plugin
  and preserves an attached instance; reload replaces its generation; enable
  also activates a disabled plugin. There is no automatic filesystem reload.
- Publication waits for successful startup. Cleanup runs in reverse ownership
  order; failed cleanup keeps ownership for retry. Failed reload is not a
  promise of rollback. Inspect lifecycle results, errors and representative
  behavior before claiming activation.
- Resident modules and shared implementation changes need an external host
  restart; plugin reload cannot replace their imported dependencies.

Slash commands are a native generation-owned contribution:

```python
controls = scope.context.port_registry.observe(CORE_CONTROL)

async def pair(action):
    result = await phone_service.pair()
    await controls.current.reply(action, result.message)

return ModuleHandle(
    module_id="phone", tier=MODULE_TIER_DETACHABLE, detachable=True,
    control_commands=(ControlCommandSpec(
        name="pair_phone", description="Pair a new phone", handler=command,
        show_in_panel=True, panel_button=True, panel_label="Pair phone",
    ),),
    control_action_handlers={"phone_pair": ControlActionSpec(pair)},
)
```

Here `command(invocation)` returns a `ControlAction` with action kind
`phone_pair`, `target_scope="phone"` matching the module id, and the invocation's
route. Import `CORE_CONTROL` from `pal.control.runtime_contracts` and
`ControlActionSpec` from `pal.core.control_action_registry`. Declare `core:control`
in `requires_ports` when using its query/delivery interface. Business handlers are
async and return `None`; they deliver their own result through this Core port.
Custom button parsers are declared in `ModuleHandle.control_interactions` as
`ControlInteractionSpec` values. PluginHost validates and publishes these declarations, cleans them
up on withdrawal or rollback, and refreshes the common channel catalog. Do not
manually mutate the router or add unregister callbacks from plugin start.

Modules can also declare a `timer_scope` opened through `CORE_CONTROL` and
`configuration_handlers` for resident configuration RPCs. Publication and
withdrawal own those contributions alongside commands and callbacks. A timer
only enqueues an event; its callback runs on the main loop, and retired owners
cannot execute queued timers or withdraw a replacement's configuration handlers.
The optional [cache reminder](../cache_reminder/README.md) is a first-party
example using those facilities without a feature-specific PalCore dependency.

Package preparation and online installation can already perform activation;
inspect their result before adding another lifecycle request. See
[package installation](../../../docs/pal_package_installation.md) and the
[self-maintenance manual](../skill/builtin_skills.py).

Resident interface upgrades must include the separately installed first-party
adapters that consume them. Check method-local imports as well as plugin startup:
an execution replacement can attach and still break calls for every module.
Use `record.execution.lifecycle_access` (`LifecycleAccess` from
`pal.execution.tool_facade`) instead of the removed private lifecycle classifiers.
Verify affected and unrelated tools through the real execution entrypoint, and
exercise lifecycle/package admission in an isolated runtime. Host CI and direct
sidecar tests alone do not validate that combination.

Keep `pal.self.maintenance` and `pal.plugin.development` in
`pal.skill.builtin_skills` aligned with public registration/import changes.
They include executable tool and slash-command examples checked by
`tests/test_plugin_skill_example.py`. Prepare matching host, adapter and native
artifacts before an external restart; restarting does not install a new plugin.
Worker/helper upgrades follow their own protocol/capability requirements.

Modules can contribute `module_observer` for synchronous derived projections of
published module generations. Core owns replay and identity-checked retirement;
Skill consumes this seam to maintain declarations. Metadata refresh uses the
same publication methods as initial loading, including Execution replacement.

`PluginHost.package_lifecycle` owns runtime replacement for both plugin and
channel-provider packages: entry withdrawal, writer admission, detach, retained
cleanup, activation and restoration. Packages stage and switch files through
that boundary, and do not stop Channel transports or inspect private generation
maps. The same owner supplies uninstall cleanup observations.

An admitted background turn retains its exact module generation. Unload and
package replacement reject an owner with active background work before cleanup
starts; finish or interrupt that work and retry. Other modules remain available
for lifecycle changes from the same turn, including exclusive tool operations.

Timers and ordinary event handlers validate their exact module registration
when triggered. Unload or replacement makes a pending callback a no-op for that
dispatch; it is neither retried nor sent to the new generation. This applies to
callbacks that have not entered yet. A coroutine already executing may continue
after unload, so callback admission does not supply an execution lifetime lease.

Each PluginScope owns an explicit registration state. Only a scope whose exact
handle acquired the module name may withdraw shared contributions; an unclaimed
attempt closes its private resources. Once public withdrawal succeeds, cleanup
retries stay private even if another plugin has acquired the same module name.
Event-source ids must be unique among live registrations, and source withdrawal
requires the original instances. See [registration ownership](../../../docs/module_registration.md)
for the production state machine and its generated TLA+ relation.

An occupied manifest module id is rejected before candidate startup. L3 provider
names belong to `l3.<provider_id>`; Execution references belong to their declared
`<module_id>:<local_name>` namespace. Both reject duplicate claims and require
the exact previous instance for release. L3 publication and data selection belong
to Memory; plugins do not restore global selection from cleanup callbacks. See
[managed Memory swap](../../../docs/pal_memory_swap.md).


Native cold storage preparation also creates the existing durable
`plugin_bundles` layout and verifies the empty configuration with the
native read-only plugin preference reader. Its persisted declaration
receipt is distinct from live PluginHost generations: previous
`attached` or load status is not proof of a current publication.
See the [Native Bootstrap](../../../src/bootstrap/README.md).

### Import-cache scope of a generation

A first-party `reload_modules` declaration identifies implementation
modules actually owned by the replaceable generation, not every module
under a convenient top-level package. Shared DTO/contract modules may
have live references outside that generation; evicting them creates
multiple incompatible Python class identities. Keep them at their owning
runtime's activation boundary. Independently restarted sidecars load
updated process code in their replacement interpreter, not by evicting
all of their package's imports from the resident. The Bunshin manifest
is an example of a scoped resident-facade declaration.

### Human controls in an installed native facet

Declare `core:control` and return a `FacetToolSession` from
`register_native_tools`. A command-only plugin can leave the tool list
empty. Supply a tuple of `ControlCommandSpec` in `control_commands` and
a dictionary from action kind to `ControlActionSpec` in
`control_action_handlers`. The synchronous parser receives the canonical
name, arguments and raw text. Return a `ControlAction` scoped to your
module with JSON-compatible arguments. The native registry resolves the
action against the original mount before calling the async handler.

Use `await pal.plugins.native_controls.reply(action, text)` inside the
handler with the exact action received. The handler returns None.
The resident owns reply routing. The default panel button and explicit
`control.command.run` both invoke the parser with source kind
`interaction`, empty arguments and empty raw text. Typed slash commands
retain their original text and use source kind `channel`.

For a custom panel button, set the command's `interaction_action_key`
and supply a matching `ControlInteractionSpec` in the same session's
`control_interactions` tuple. The callback receives an `InteractionResult`
with the panel identity, kind `control_panel`, the registered key and empty
arguments. Return a module-scoped `ControlAction` as for the command parser.
The callback receives no channel address or trusted actor. A typed command
still runs the command parser. Use a unique key outside the built-in routes.
Set `confirm_policy="confirm"` on a command or return an action with
`requires_user_confirmation=True` to require explicit human approval.
Either setting is sufficient. Keep parsers free of effects. Only the action
handler runs after approval. The resident replies with a one-use
`/confirm plugin-<id>` valid for 60 seconds on the original human scope.
Socket clients must reuse the connection. An intervening ordinary message
or a wrong confirmation cancels the pending action. A confirmed action
uses the original parsed arguments even if the plugin's data has since
changed. Check mutable preconditions in the handler. The confirmation
prompt names the command, module and action kind. It omits argument values.
Free-form interaction inputs remain unsupported on this path.

Public channel menus have at most 100 entries across all mounted owners.
Canonical names use 1–32 lowercase ASCII letters, digits or underscores.
Trimmed descriptions use at most 256 Unicode code points. Hidden commands,
aliases and blank descriptions consume no menu entries. An invalid or
oversized projection fails before the native registry commits. See the installed example
in `tests/test_native_plugin_controls.py`.

`native_text.NativeTextRun` is the isolated text presentation adapter for
one run. Its constructor takes pre-captured public endpoint facts, an
optional selected endpoint and a bound async exchange. The caller must
retire it on generation retirement or run closure, including cache-only
runs. Capturing a name cannot select another endpoint. Only the original
objects are usable for that run. This local check is a programming guard.
The resident must validate scope, run, generation and endpoint authority
before accepting any request. The adapter never retries a generation.

`native_text_mailbox.NativeTextMailbox` runs on the facet loop. Its
descriptor signals a single pending request. The language port takes
the ticket and typed request through Portal, and settles only that ticket
on that registration. The facet joins accepted work even on cancellation.
Calling close during an exchange revokes new work and reports the
outstanding operation. Close again after the join to release the sockets.

### Resident emotion renderers

An installed `service.v1` renderer can declare `requires_plugins = ["emotion"]`
and publish its receiver lookup through the existing plugin session. For
example, a renderer whose `panel.send` raises on rejection can return

```python
from pal.emotion import EmotionReceiver
from pal.execution.native_tool_facet import FacetToolSession
from pal.plugins_builtin.emotion_contract import publish_renderer

def panel_session(panel):
    def receivers():
        return [EmotionReceiver("panel", frozenset({"happy", "wink"}), panel.send)]

    return FacetToolSession(close=panel.close, publication=publish_renderer(receivers))
```

The stable publication type lives outside both reload scopes. The facet
binds a snapshot of publishers to each invocation generation. A renderer
can publish without declaring any model tools. The coordinator keeps one
fixed string input for `show_emotion` and reports accepted, unsupported
and failed targets separately. Acceptance means the receiver accepted
the request. Hardware display completion is outside the receipt.

### Static guidance for native tools

A packaged builtin registering its own tools may return a tuple of
`FacetDeveloperGuide` values on `FacetToolSession.developer_guides`.
These are static instructions for the next fixed prompt. Keep them in
data-only modules so registration can load them without a Python prompt
compiler. Dynamic tool results and skill content use the existing context
delivery path. Handler refresh cannot replace the guides.

The facet checks module ownership and stages guides with the tool bindings.
The native manifest accepts at most 64 entries in total. Each has a section,
title and text of at most 16384 UTF-8 bytes each and an integer priority from
0 through 100. Only developer sections other than persona are eligible.
The resident owns system instructions. The language image ABI is 62.
