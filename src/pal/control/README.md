# control

Owns:
- channel-neutral command and interaction protocols
- deterministic invocation parsing and registered parser dispatch
- command catalog, menus and the generic control panel
- protocol error presentation

Does not own:
- model settings, endpoint refresh or model-selection workflows
- memory review, compaction or reset semantics
- module business effects or their domain-specific presentation
- tool execution, open-ended reasoning or durable truth

Native startup binds the human scope codec and event grammar before
runtime composition. The same scope resolver is used by channel ingress,
control events and the core's opening delivery binding. The Native
scope owner checks explicit target scope and named identity priority;
it requests canonical scalar spellings only for the legacy fallback
hash. Named routes never serialize unrelated user text or provider
metadata. The Python language edge supplies normalized scalar spellings
so the existing Unicode and arbitrary-width-number compatibility is
retained. Structured versus text slash grammar and raw text reconstruction
are Native operations. The Native event grammar only admits channel
slash events; ordinary user text and non-channel sources cannot select a
command through this grammar. Existing provenance admission, registered
pure parser callbacks and owning domain authorization remain separate.

Native interaction grammar ABI 1 handles the generic human button key
classification and dispatch envelope in the actual ControlPlane. It
normalizes required header fields and selects flat argument positions or
retains the nested argument map. Only header spellings and field-name
facts cross Portal; opaque argument values, routes and channel provenance
stay at the language boundary. Registered interaction and command
parsers retain their original precedence and callback contract. The
action router still owns exact generation pins, and action authorization
and callback effects use their existing admission path. A decoded
button cannot manufacture a trusted actor or native action binding.

Modules declare slash commands in `ModuleHandle.control_commands` and button
parsers in `control_interactions`. `ControlCommandSpec.handler` and
`ControlInteractionSpec.handler` are pure parsers returning a `ControlAction`.
`ControlPlane` starts empty; resident modules and plugins use the same declaration
path. Only generic `control.command.run` and `control.action.dispatch` button
protocols live in the router.

In Native Bootstrap, the committed RouteRegistry owns command membership,
order and alias relations. The configuration status contract (v2) derives
the sorted names and alias count from one exact generation without
materializing Python handler payloads. The language edge only converts
these detached facts to the existing `control.inspect` response.
Independent Native Host uses the same status projection for the existing
`pal control status` CLI. The portable registry retains its corresponding
snapshot under the original lock as the differential oracle.

`ModuleHandle.control_action_handlers` maps action kinds to `ControlActionSpec`.
Its async handler executes the owning module's business operation and returns
`None`. It uses the `CORE_CONTROL` port (`core:control`) for queries, replies,
interactive delivery and coordination. There is no result-shape negotiation or
Core branch for a module's command name. Domain rendering lives with its module.

Interaction message bodies use ordinary Markdown. The owning module writes the
headings, emphasis and grouping; channels render the same body using their
native presentation. Button labels remain plain text and action payloads are
independent of presentation. Escape dynamic literals before embedding them in
Markdown (see `markdown_literal` in `presentation.py`).

A normal slash request is local control work: Core admits it, supplies status and
routing, dispatches its action, and releases its reservation on completion or
failure. It does not create an LLM turn or append L1 history. `/btw` explicitly
starts a transient dialogue turn through its Core-owned handler.

Core's control port supplies runtime snapshots, pending-request leases, delivery,
current prompt capture, configuration-change coordination and context-change
leases. The module decides which operation to request and what to tell the user.
Core owns scheduling barriers and atomic commit checks. Modules opt into controls
allowed during maintenance using `ControlActionSpec.allow_during_maintenance`.

`open_timer_scope()` schedules cancellable one-shot events for main-loop
execution. Declare the scope as `ModuleHandle.timer_scope`; withdrawal cancels
its timers even when their events have already entered the queue. Pending
requests use separate expiry events, with typed UTC datetimes internally and
ISO strings only when rendering UI. Renewal and execution update their timers.

`ModuleHandle.configuration_handlers` contributes owner-specific async
configuration operations to the resident RPC router. They publish and withdraw
with the module generation; Control only routes operation names and awaits the owner’s complete RPC result.
The Native-profile configuration roster is a separate instance of the
existing native PortRoster, bound at cold composition. A module publication
retains the exact opaque callback tuples supplied to that roster. Claims
are batch-atomic under the existing adapter binding boundary; rollback
and withdrawal consume those same tuple identities, even if a successor
reuses the same callback object. The human RPC service observes the live
roster and revalidates the exact binding under its existing lifecycle
gate. This does not change RPC admission, callbacks or permissions.
Configuration-service shutdown owns its drain task through caller cancellation;
already-started owner operations finish before their dependencies can close.
Identity, Memory, Control and optional modules use this same path.

Modules can contribute `control_status_provider` for `/status` and
`control_observers` for configuration and semantic lifecycle notifications,
including `core.user_activity`, `core.turn.settled` and `core.context_change.started`.
Observers are declared async
callbacks; Core does not scan ports for optional methods. Observer failures keep
private diagnostics and report the owner's concise cause to the initiating module.

PluginHost publishes declarations only after startup and capability publication
succeed. Names, aliases and button keys are validated before a declaration becomes
visible. A collision rejects the complete declaration. Unload and rollback
withdraw commands, buttons, action handlers, status and observers before resource
cleanup. Retirement checks identity so an old generation cannot remove its
replacement. Declarations published before Control attaches are installed when
its router becomes available.

Set `show_in_panel=True` and provide a description to publish a command to channel
menus; `panel_button=True` also adds a control-panel button. Catalog changes wake
Core and are coalesced. Core delivers catalog updates without a model call;
providers render that catalog instead of maintaining independent command lists.

With Native Control Routes selected, a detached command-catalogue receipt
comes from the C++ registry's committed mount generation, in declaration
order. It groups the first command key for each slot and its aliases; the
facade attaches the original immutable presentation spec using exactly that
mount/slot. A stale revision or a mismatched payload is refused, never
advertised from the facade's cached callbacks. Interaction/action entries
are not command-catalogue rows. The same read-only contract serves the
independent native human command panel; it does not admit or invoke a
command, and model requests do not consume this catalogue.

In the mixed native composition, the same committed catalogue supplies the
display-only fields for the C++ panel text and menu projection. The language
facade attaches the immutable command specs using the exact mount/slot and
converts the returned text and menu rows to channel-neutral delivery values.
Markdown quoting, Unicode whitespace stripping, and menu-description
projection are native. Button presentation and plugin parser callbacks remain
separate; this projection carries no callback or action authority.

The runtime snapshot includes prompt-log policy for module startup. Background
work uses `delivery_binding_for_turn()` and `start_background_turn(owner=..., kind=...)`;
Core owns admission and all turn initialization/teardown, while the module owns
its observations and completion bookkeeping.

For internal observation turns use `offer_background_observation()` instead of
constructing a `TurnContinuation` or a generator in the module. The request holds
the typed event, its original delivery binding, and the initiating correlation ID.
The resident may refuse without consuming the observation. An admitted run returns
separate stop and joined-completion operations; requesting stop does not cancel
the receipt or release the source's bookkeeping before resident teardown.

Slash handlers, configuration RPCs and module notification callbacks share the
runtime lifecycle fence with tools. Unload waits for admitted calls to finish;
queued calls recheck their captured registration and cannot enter a replacement.
Control actions declare `lifecycle_access` when they require exclusive access or
manage admission themselves, as Core's tool forwarder does. Configuration RPCs
use shared access and receive the resident gate at composition.

Module timer callbacks check their bound registration immediately before
execution. A retired owner skips that trigger; a callback already executing
keeps its normal coroutine behavior. Local slash/RPC handlers retain their
separately declared lifecycle admission policy.
