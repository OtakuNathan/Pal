# channel

Owns:
- endpoint runtime instances and their parent management layer
- inbound mailbox and outbound outbox runtime
- normalize, reply routing, and response handles
- active text delivery resolved by configured endpoint id
- adapter registry for legacy/transport compatibility
- resident provider registry and endpoint management; PluginHost owns provider code generations
- stable per-endpoint hubs across transport attach/detach
- delivery diagnostics for queued replies and hub-buffer pressure
- channel-neutral interaction status and callback mapping

Does not own:
- memory truth
- tasking truth
- control reasoning
- execution side effects

Exposes:
- `EndpointConfig`
- `ResponseHandle`
- `ChannelMessageReceipt`
- `ChannelMessage` (`text` fallback plus optional provider presentation tag/payload)
- `ChannelEnvelope`
- `ChannelEndpointBase`
- `ChannelEndpointQueueBase`
- `ChannelRuntime`
- `ChannelAdapterRegistry`
- `ChannelEndpointRegistry`
- `ChannelEndpointProviderManager`
- `ChannelProvider`
- `ChannelProviderContext`
- `ChannelEventSource`
- `QueuedReply`

The selected Native bootstrap binds the fixed endpoint data contract
(ABI 1). The one FF data owner is transferred from cold startup/recovery
configuration into the actual channel provider manager and its existing
repository facade. It owns endpoint upsert/lookup, enabled and detached
persistence, and transactional shallow binding-metadata merges. Records
are detached values, not ORM entities, provider handles or delivery
authority. Opaque provider fields remain local, including wide JSON
integers. Missing/invalid storage and conflicts refuse with explicit
storage extent; no additional provider access or authorization is
introduced. The portable setup/repository remains a separate path.

Interaction rule:
- channel normalizes external ingress before it reaches `PalCore`
- every endpoint receives the same provider-neutral stream events. TTY and the
  recovery socket may render deltas immediately; Telegram accumulates them,
  keeps tool rounds silent, and sends only the terminal answer
- reply completion for a turn means "accepted by channel outbox"
- tagged messages remain ordinary user-visible replies: providers may enhance
  known tags, while unknown tags must deliver the complete fallback text
- actual delivery success/failure is emitted later as channel-side diagnostics
- concrete endpoint implementations inherit `ChannelEndpointQueueBase` and fill in:
  - `normalize_raw(...)`
  - `send_reply(...)`
  - `inspect_health(...)`
  - `inspect_auth_state(...)`
- active delivery is a separate contract from replying to a turn:
  - LLM-facing: `send_channel_message(channel_id, message)`
  - runtime: resolve one attached, enabled endpoint by `channel_id`
  - endpoint: `send_message(message)` using only its persisted binding
  - provider-specific recipients are never accepted from the LLM
  - the default endpoint implementation reuses the reply outbox only when
    `derive_default_reply_target()` yields one unambiguous bound recipient
  - reply-only endpoints (including the local socket endpoint) reject active send
- concrete endpoints may override the channel-neutral interaction hooks:
  - `apply_control_catalog(...)`
  - `apply_interaction_status(...)`
  - `open_or_update_interaction(...)`
  - `resolve_interaction(...)`
  - `emit_interaction_result(...)`
- Telegram separates approval/question/review details from a short decision
  message. Long details become UTF-8 Markdown documents; existing identical
  Bunshin attachments are reused. The provider owns message ordering, durable
  card/detail targets and stale-message rejection. Producer action payloads and
  decision authority retain their existing channel-neutral contracts.
- `ChannelRuntime` is the core channel bus for endpoint instances:
  - it lists endpoints
  - polls each endpoint mailbox
  - flushes each endpoint outbox
- `ChannelEndpointProviderManager` is the parent management/introspection router:
  - it registers channel providers
  - maps persisted endpoint type keys (`channel_kind`) to providers
  - dispatches attach/detach/endpoint restart and introspection by `endpoint_id`
  - accepts channel extensions installed by PluginHost
  - keeps endpoint identity and buffers when a plugin generation is detached
- runtime-root channel providers live under:
  - `runtime_root/channel/providers/<provider_id>/provider.toml`
  - the manifest points at provider-owned Python code, usually `entrypoint = "runtime.py"`
  - PluginHost adapts this legacy manifest in place; attach validates the provider
    contract and establishes endpoint hubs. New plugins declare endpoint types
    in plugin.toml so discovery can establish hubs without loading code.
  - build code may register reverse-order cleanup callbacks; optional provider
    `attach`/`detach` hooks share the loaded-code RAII lifetime
- provider-owned mutable state lives under:
  - `runtime_root/data/channel/<endpoint_id>/`
  - providers choose their private representation inside that directory
  - provider state is not part of Pal's central channel binding schema
- channel providers own their concrete lifecycle and endpoint introspection:
  - endpoint construction/deserialization
  - attach/detach/restart implementation
  - auth/health/backlog/inspect payloads
  - channel-specific interaction rendering and callback parsing
- endpoint nodes expose only their own introspection/configuration surface:
  - `inspect`
  - `auth_state`
  - `set_auth_material`
  - `health`
  - `backlog`
- endpoint nodes do **not** expose `attach/detach`; those are channel-parent
  management actions
- channel root and the recovery socket endpoint are core runtime components and
  cannot be detached
- `manage_channel_endpoint(operation=restart)` refreshes one endpoint connection without evicting
  provider modules; `manage_plugin(operation="reload")` replaces the provider generation and restores
  eligible endpoints; `rescan_plugins` discovers metadata and physical removals.
  Use `manage_plugin(operation="attach")` after discovering a newly installed inactive plugin.
- `manage_channel_endpoint(operation=attach)` restores an explicitly detached endpoint. Repeating
  attach on a stable attached transport preserves that instance and reports
  `changed=false` and `transport_restarted=false`; it does not prove connection
  health. Conditional health/restart affordances guide connection repair.
  `manage_channel_endpoint(operation=restart)` replaces the transport when an attached connection
  has failed. Core endpoint reload uses restart, while core attach preserves it.
- Native composition retains one C++ physical HubDirectory:
  - endpoint identity and exact mount pin, committed transition epoch,
    diagnostics and recovery identity are native owner values;
  - provider callbacks and transport-specific payloads remain Python
    adapters; the existing native HubOwner and DeliveryBuffer implement
    lifecycle and delivery receipts;
  - removing/recreating the same endpoint name retires the old mount;
    stale provider facades cannot mutate the new physical hub.
- EndpointHub is the internal registry and comes early/leaves late. It owns
  endpoint identity and ordered backpressure while transports and code are
  absent. The LLM execution registry comes late/leaves early: detach withdraws
  capability first; attach publishes only after transport startup and backlog
  drain. Physical removal reroutes remaining backlog to the recovery socket and
  deletes the hub. Lifecycle gaps are retryable and do not trigger Safe Mode
- `lifecycle.py` is the executable EndpointHub reducer source of truth. The
  reducer owns lifecycle state, physical/transport presence, capability
  publication, publication intent, and buffer guards as one snapshot. Its
  complete generated relation and the origin/socket protocol model live in
  `spec/channel`; run `scripts/check_channel_tla.sh tla2tools.jar` after changing
  lifecycle or fallback semantics
- detachable providers are not imported from `site-packages`; deployment,
  replacement, and removal happen entirely within the selected runtime root
- only channel-neutral operations are exposed to `Pal/LLM`; provider-specific
  target addressing stays private to the endpoint
- secrets/tokens are write-only; introspection never returns them

Silent output:
- The built-in `null_channel` plugin provides the endpoint named `null`, an
  intentional discard destination similar to `/dev/null`. It accepts replies,
  stream updates, attachments and interaction/status messages without transport
  I/O, callback state or replay. Normal outbox flushing acknowledges replies
  and attachments; no recipient or connected reader is required.
- Loading the plugin creates its default endpoint only if absent. Reload keeps
  the endpoint's existing enabled/detached state. The endpoint and plugin use
  the ordinary channel/plugin lifecycle controls.
- The recovery socket is a communication endpoint: unread data can cause
  backpressure or ACK timeout, and unacknowledged frames may be replayed after
  reconnection. It is not a discard destination.

Channel plugin contract:
- New packages use a normal `plugin.toml` with `lifecycle_protocol = "raii.v1"`,
  `requires_ports = ["channel:provider_manager"]`, and a `[channel]` table with
  `endpoint_types = ["my_protocol"]`.
- `start(scope)` returns a `ModuleHandle` with
  `channel_extension=ChannelExtension(provider=provider)` from `pal.channel.plugin`.
  The provider id equals the owning plugin id. Its endpoint types must match the
  manifest. PluginHost installs the contribution and registers generation cleanup.
- The provider implements the existing ChannelProvider contract. Optional
  attach/detach hooks and build cleanup retain their retryable ownership.
- Endpoint detach does not unload a plugin. Plugin detach stops its transports
  while retaining hubs and endpoint binding/attach intent; plugin attach restores
  eligible endpoints. Disabling the plugin cannot be bypassed by endpoint attach.
- A removed package is detached before hub removal and recovery rerouting.
- Legacy `provider.toml` enabled state initializes plugin settings; later
  enable/disable operations use PluginHost. No runtime files are moved.
- Python compatibility methods `reload_provider` and `rescan_providers` delegate
  to PluginHost when composed; separate model-facing provider lifecycle tools
  are no longer published.

Current-peer reply checks query the host's `TURN_IO.capture_delivery_binding()`.
Channel does not inspect PalCore or its active-turn registry; embedded and role
hosts provide the same routing query contract.

Capability refresh uses MainContext's staged replacement. Failed declaration
publication restores the previous compiled Channel surface with fresh callable
tokens before the hub reducer rolls back its visibility transition. Handle mount
state always reflects a real registry entry, including after failed refresh.

### Turn observations

The resident fires `turn.start` and `turn.end` through the Portal
`post_core_observation` binding. Each active physical adapter subscribes
on its own event loop. Its TurnObserver tracks typing by turn ID, endpoint
and reply target. The provider owns how to display and refresh typing.
Quiescing withdraws the subscription and releases its typing owners.
Reload and mailbox overflow replay the active-turn snapshot. Runtime
status callbacks receive separate copies so a failed or mutating callback
cannot interfere with typing recovery.

### Tool result echoes

Providers can implement `async render_tool_echo(handle, frame)` to
receive detached tool facts for the originating chat. The optional
mailbox has its own capacity and never gates a reply. The provider
decides what to display. Use `BaseToolRenderer` from `pal.channel.tool_echo`
for a shared default, then override `render_tool` for individual tools.
Return `None` to ignore a receipt. See the
[channel contract](../../../docs/pal_channel_contract.md#channel-display-policy)
for a working example and the public payload limits.

### Native hub lifecycle authority

Native resident composition supplies a native endpoint lifecycle owner for
each physical endpoint hub. The C++ owner retains its committed snapshot
and one exact prepare/commit/abort receipt. Both the logical lifecycle
topology and the publication transaction are generated by Jacquard. The
actual transport/backlog guards remain explicit value checks. Python
mirrors the owner's detached receipt for existing provider adapters; it
does not run the legacy reducer on native physical hubs.

Visibility projection observes the candidate synchronously. A successful
projection commits its exact ticket; a refused projection aborts that same
ticket and restores the committed observation. A stale or foreign-owner
operation is refused. This does not change provider transport callback,
buffer or external access policy. The Python reducer remains the
independent legacy comparator.

Native physical hubs also select the native delivery buffer. Ordered slot
membership, sequence/slot version, UTF-8 text and reasoning, byte budget,
adjacent merge/replacement and selected stream removal are C++ owned.
Provider-specific payloads remain detached in the Python adapter by exact
payload ticket. The native receipt drives their retirement; no second
Python order list is maintained. Buffer pressure remains a soft bound,
and ordinary reply/transport behavior and provider ownership are unchanged.


Native delivery claims retain the exact presented head until the
provider callback returns its settlement. Reentrant appends cannot
merge into that head; pending cancellation cannot discard it. The
global fallback reply, attachment, stream and status queues use the same
owner in FIFO (no coalescing) mode. The existing transport adapters and
retry/diagnostic policy are retained; a lost receipt is an explicit
unresolved delivery, never an implicit resend.

The native fallback reply owner also rotates the exact claimed slot on a
retry disposition, without recreating the Python reply DTO. It advances
attempts and keeps the original payload ticket. Failure-report cooldown
and retirement are owned by that same native queue.

Native bootstrap also selects the native last-user-route owner. The
original `channel/last_user_route.json` remains interoperable with the
legacy runtime. The provider reply target is opaque JSON and never
model history metadata. Python retains only detached presentation DTOs;
native mode owns the cached route and atomic disk publication, reporting
the exact failure/publication extent through Portal. This operation
retains the synchronous call contract (the native binding releases the
GIL).

The optional independent Native provider composition also exposes the
narrow `native_physical_queue.NativePhysicalQueue` facade: it accepts
normalized human envelopes, keeps their response handles provider-local,
and exchanges detached human input and presentation with the typed Portal
physical adapter. Its native-facing methods transfer bounded queue values
only. A provider lane renders and returns a distinct delivery receipt;
the native Resident owns human control routing and turn lifecycle.
The physical lane budgets 15 seconds per presentation from queue admission,
including time spent behind earlier work. Expired work cannot begin a send.
A cooperative render timeout produces a failed receipt. A submitted task
notice whose delivery cannot be proved retains uncertain submission.
The native queued transport has a separate five-minute watchdog for missing
receipts. A lost receipt or a non-cooperative provider still fails the
listener. These deadlines do not change the local socket write timeout.

`native_physical_provider.PhysicalProviderRegistry` and
`native_endpoint_adapter.NativeEndpointAdapter` now supply the reusable
provider-local effects for that boundary. Native passes an exact,
non-reused physical mount ticket; the registry retains only that
instance's resources and never acts as a core/plugin lifecycle owner.
The cold physical binding also carries the exact Native Control public
command-menu projection, as a detached immutable tuple of names and
descriptions. The provider may render this menu, but never interprets
it as command authority. Duplicate or malformed rows are refused rather
than being independently normalized or filtered.
Interactive Control panels use a separately negotiated physical
capability and opaque selection tag. A model-menu capability cannot
admit a Control-panel selection; the event must be a trusted human
interaction result and carries no input value. The Native Control
owner owns all route resolution and pending permit admission.

Interactive providers can opt in with `PhysicalRegistration(selection_ack=True)`.
When `binding.selection_ack` is true, keep the selected card revision until
the resident accepts the input. Deliveries with `kind="selection_ack"` carry
`(("selection_ack", identity),)` on the original response handle. Match the
session and pending request before retiring that revision. This one-way
notification has no delivery receipt. Keep the reply route for the actual
outcome, including a possible refusal. Unselected cards can still expire
or be withdrawn independently.

A provider explicitly supplies its normalized actor/body projection and
actual async physical render callback. The provider-owned event loop
executes startup, presentation, quiesce and stop on one lane. The Native
Portal caller exchanges bounded values only in steady state. A startup
failure still joins cleanup; a failed or unconfirmed cleanup retains
the exact owner and refuses success. Exclusive physical ingress on the
existing endpoint base reports refused offers instead of putting them
back into the portable business mailbox. It is a distinct opt-in
provider facade, not a second Native core or the old ChannelRuntime.

Physical providers supporting detached cards opt in via
`PhysicalRegistration(..., interactive=True)`. The exact mount
receipt carries its wake descriptor and capability. An ordinary
integer descriptor remains the noninteractive contract. Native cards
arrive as `("interaction", mode, projection_json)` frames, where mode
is `open`, `update` or `resolve`. The projection includes only public
presentation, revision and opaque button tokens. The provider must
render and return the actual physical receipt, authenticate the actor,
normalize the selected card ID and token, and emit an
`EventKind.INTERACTION_RESULT` envelope with body
`("interaction", card_id, button_token, input_value_or_none)`.
The native owner checks the exact token, physical scope, durable
revision and expected input. A user-message envelope cannot carry a
selection, and a selection envelope cannot become a model body.
The provider does not resolve the token into business action arguments.

The optional detached Memory sleep notice is narrower than ordinary
presentation. A physical registration explicitly opts in with
`sleep_notice=True`. Its existing render callback must implement
`kind == "maintenance"` as a separate fixed human notification and
return only after physical delivery/flush. The queue retains one exact
provider-owned handle from an explicitly selected persistence snapshot, independent of
terminal reply retirement. It never constructs a handle from persisted
JSON. The notice command carries only its receipt ticket, correlation
and matching opaque serialized target; the content is fixed, and
ordinary presentation cannot select the maintenance kind. The same
bounded queue credit, actual receipt and mount retirement rules apply.
A replacement snapshot before rendering, a stale mount or a cold
instance with no observed route refuses the request rather than
redirecting it. Auxiliary review/diagnostic snapshots do not replace
the selected route. The Native physical image ABI 15 advertises the
capability in the exact mount receipt; providers without the capability
keep their old ordinary tuple/descriptor shape. The common resident
submits the notice only under its Memory maintenance lease, and
rechecks the identical persisted route before freeze. A cold instance
does not fabricate a previous provider handle from disk. Real deployed
provider registrations still need to opt in and implement physical
delivery/flush.

### Installed physical provider contribution

The independent Native Channel owner also observes runtime-installed
`<runtime_root>/channel/providers/*/provider.toml` declarations. Such
packages are distinct from generic plugins. An installed provider
may opt into the physical facade with an exact manifest extension:

```toml
[native_physical]
module = "pal.channel.native_installed_provider"
endpoint_types = ["example_channel"]
```

Its normal explicit `provider_id`, `version` and `enabled` fields
remain authoritative. The initial Native language registry must bind
the exact provider/version/module/kind. Cold observation is read-only,
under the retained root/package lease and same endpoint inventory
snapshot; disabled providers remain unmounted, duplicate claims
refuse, archive directories do not participate, and a legacy package
without a declared native contract is not silently adapted.

For a normally installed package (directory named by its provider ID),
`native_installed_provider` loads only its fixed
`native_physical.py` contribution under an isolated package namespace.
The contribution exports `native_registration()` returning the
existing `PhysicalRegistration` with the exact declared identities and
the actual provider factory. Relative imports stay in the package;
the legacy manager entrypoint is not invoked. Registration is
declarative, and the factory's physical startup/render/cleanup remain
on the provider lane through the same registry, queue and receipt
contract. An attempted mount is retained until exact cleanup joins.
Physical language ABI 51 separates the provider code generation from
each endpoint ticket. The native factory uses its first mount ticket as
an opaque generation key. Endpoint reconnection reuses that generation.
The adapter binds the key to the exact directory, provider, version and
declared kinds. Each generation has a private import namespace. The
contribution and its Python source dependencies bypass timestamp-based
bytecode caches. Release removes only that namespace and its import hook.

The factory checks the expected generation on release. A stale request
cannot evict a successor. An attempted queue, including one still awaiting
cleanup after startup failure, prevents release. The next mount after
successful release loads fresh code at the same installed version. This
provides the physical operation for replacement.

In ABI 52 an installed provider with configured live endpoints can be
managed through the resident's existing indirect manage_plugin declaration.
Attach preserves live instances. Detach and reload first check all affected
endpoints. An admitted reply, outstanding delivery, cache card or pending
ingress prevents withdrawal. The adapter fences each empty queue until
the resident either resumes it after a sibling refusal or closes it.
A request that arrived through the target provider must get its reply
before that provider can be withdrawn. Use another channel for the reload.

The native Hub keeps its directory entry while detached. Successful release
permits fresh same-version code and a new reply namespace. Failed replacement
leaves the provider detached and reports committed withdrawal. A successful
cleanup permits a subsequent explicit attach. Failed physical cleanup
prevents reuse. The configured socket remains available. Provider startup
preferences, changes to the installed roster and hot plugin command menus
are separate operations outside this contract.

The actual Telegram 0.3.6 provider implements the installed Native
human text/image contribution. Physical settings are read only for
the one selected endpoint; provider credentials and reply metadata
never enter the semantic body. A registration may declare a bounded
cold lifecycle interval (`lifecycle_seconds`, at most 120 seconds)
for its own SDK startup and joined cleanup; this does not alter the
native steady-state physical receipt deadline or grant additional
presentation authority.

Telegram 0.3.7 also implements the current Native Memory review card
projection. Its ephemeral UI owner retains only exact card/prompt
message IDs, actor/thread/chat and opaque token mappings. The Native
Memory owner alone interprets the token and modifies durable review
state; no legacy approval store is mounted. The physical mapping is
published only after presentation receipts, refuses old revisions and
foreign actors even within a paired group, and is recreated from the
durable review on explicit reopen after retirement.

The common independent Resident can derive the cold physical language
registry from the actual installed `native_physical` declarations
under its runtime/package lease. This removes the requirement to
hand-maintain an additional registry JSON for installed Channel and
Memory facades. The explicit language image interpreter/import roots
are supplied separately, and the actual configured endpoint selection
still checks the matching provider identity. The public full-resident
activation gate is not implied by this composition.

The optional `cache_notice` physical capability uses a fifth
open-receipt field and a separate fixed `submit_cache_notice` Portal
operation. The only accepted payload is a typed estimated reminder
(identity, three opaque tokens, counts and a closed fallback reason)
or withdrawal of that exact identity. The queue retains the
previously observed provider-owned handle until its withdrawal joins;
new ingress cannot redirect it. A queued show replaced before
physical execution is known absent; its withdrawal needs no provider
effect. A failed/unknown show does not lose its cleanup obligation.
Other physical providers retain their existing receipt shapes.

### Detached task notices

The optional tenth queue opening field opts into the Portal operation
`submit_task_notice`. Its payload contains a physical ticket, original
control scope, opaque provider target, delivery ID and plain text. It does
not borrow an active turn or use the most recently observed route. The
provider checks the target against the opening scope and its current
binding before sending. A task receipt has one logical unit. Code 0 with
extent 1 confirms provider acceptance. Code 1 with extent 0 is reserved
for a proven refusal. Code 2 reports uncertain submission. A deadline or
provider failure while a ticket is outstanding also settles as uncertain.
Only the resident can return that disposition to the task producer.

### Multipart task receipts

The physical provider may also declare `task_attachment=True` together
with `task_notice=True`. Each operation carries one detached text or
file value. File fields are the local path, display filename, MIME type,
caption and content SHA-256. The file value is accepted only by a provider
that opted in. The socket adapter keeps its local attachment frame format.

With physical image ABI 36 the settlement reply can contain the next
part of the same delivery. Each part gets a fresh claim and a physical
ticket. The resident requires the same delivery ID and original route
throughout a continuation. A refusal or unknown extent cannot authorize
the next part. The producer owns the ordered part keys and durable ACKs.
