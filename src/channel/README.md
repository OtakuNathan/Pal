# Native endpoint hub lifecycle

hub_phase.inc is the sole native logical topology and
hub_publication_phase.inc describes exact candidate publication. The
value reducer uses only the Jacquard-generated edges, with explicit
resource and backlog guards, and the owner retains committed/candidate
snapshots on the channel owner lane. A candidate is observable for
synchronous channel visibility projection; committing consumes its
exact ticket and aborting discards it without changing the committed
snapshot. Neither operation admits a channel action or sends data.

The Python channel facade retains provider adapters, delivery buffers and
transport cleanup; the native composition selects this owner for every
physical endpoint hub. The legacy Python reducer is an independent oracle
for the complete finite snapshot/action/backlog domain.

Validation:

- native_channel_hub_test: native exception-disabled owner and guards.
- tests/test_native_channel_hub.py: actual Portal bridge exhaustive parity
  (every valid/invalid snapshot and action) and real ChannelRuntime drain,
  publication refusal, rollback and detach.
- spec/check_channel_hub.py: generate/check both Jacquard relations,
  actual TLC and exact publication safety with rejection mutants.
- The original spec/channel/EndpointHubLifecycle.tla remains the
  resource/lifecycle oracle with its generated legacy implementation
  relation.

This is the lifecycle component, not the complete independent native
Channel Runtime. Ingress/outbox and provider composition remain separate.

## Physical hub delivery queue

The native DeliveryBuffer is the sole sequence, byte accounting, text and
coalescing owner for native physical hubs. It retains adjacent text deltas
and exact status replacement, including original sequence/time, attempts,
and delivery identity. Status/attachment provider metadata remains opaque
in the language adapter; it supplies the legacy response-handle equality
and status-owner equality facts and the admitted opaque display size.
The adapter owns only payload tickets, never queue order or merged text.

Slot versions distinguish an old delivery observation from a coalesced
replacement with the same sequence. Pop and selected stream cancellation
require the exact observed revision; invalid selections are atomic
refusals. The Jacquard delivery claim phase pins an exact head until its
accepted or retained receipt. During a synchronous provider callback,
new adjacent updates cannot change the claimed head, and cancellation
only removes pending stream rows. A nested flush does not present the
same claimed head again. An unproven mutation or callback receipt
retains the payloads and refuses subsequent use instead of guessing a
rollback or repeating the delivery.

The buffer has soft pressure thresholds, preserving critical deliveries
instead of dropping them. The overflow indicator remains latched until
the next pressure reset. The existing Jacquard hub lifecycle consumes
the actual queue emptiness fact. The same native owner in explicit
uncoalesced FIFO mode owns all four global fallback outboxes. The
existing provider callback policy consumes one exact claim at a time
from the initially admitted batch; retries/new rows are appended behind
it, not immediately retried in that batch. Ephemeral fallback stream and
status rows take the existing discard path. Provider-local transport
backlog remains separate ownership work.

The standalone native_channel_buffer_test is exception-disabled and the
Python differential tests exercise legacy order, coalescing, cancellation,
bytes, recovery reroute and refusal behavior against the actual bridge.
spec/check_channel_delivery.py verifies the generated claim relation and
actual TLC settlement safety with rejection mutants; the integration
tests exercise reentrant delivery and explicit retain/accept behavior.

Global FIFO reply retries are exact claim settlements, not a second
enqueue authored by Python. The native Retry edge rotates the existing
payload ticket to a fresh tail sequence, advances its attempt count and
preserves text and opaque provider metadata. Only the explicit existing
fallback retry disposition may select that edge. Diagnostic publication
follows the queue settlement, using the actual claimed attempt. The
native fallback failure ledger owns same-reason cooldown and terminal
retirement; the provider callback still supplies the existing
transient/permanent classification and safe diagnostic.

The last ordinary turn's opening route has a separate native persistence
owner. Controls, interjections and notices leave this destination intact. Native bootstrap selects it in the actual ChannelRuntime.
It reads and publishes the existing `channel/last_user_route.json`
format, with the provider-specific reply target represented as opaque
JSON bytes rather than model IR. Wide integers and the legacy JSON
constants survive the round trip. Python materializes only detached
ControlRoute values for presentation; it no longer retains a parallel
cached route in native mode.

Publication uses a private temporary file, file fsync, atomic rename
and directory fsync. The typed receipt distinguishes pre-publication
failure from a visible commit with a subsequent durability error. The
old synchronous persistence contract remains; the Portal binding
releases the GIL during the native operation. Missing records are not
negatively cached, and a failed pre-publication save leaves the previous
snapshot intact. Standalone exception-disabled and legacy differential
tests cover this boundary independently of model history or delivery.

Plugin teardown may originate on the legacy synchronous lifecycle
worker. Native hub withdrawal and unstarted transport removal must
return to the channel owner loop. Bootstrap binds that loop for
teardown even if the runtime never started. This preserves the owner
check rather than weakening it or moving an already-live native
owner to a worker thread.

## Physical hub directory

The transitional Native-backed composition constructs a single
`HubDirectory` before composing its Python facade graph. It owns all admitted physical
hub identities and their existing Jacquard lifecycle/publication
owners, monotonic mount pins, transition epochs, diagnostics, and
the selected recovery endpoint. Discovery updates nonempty identity
fields without replacing the physical generation; retirement requires
the exact pin, no pending lifecycle candidate and the absent state.
A recovery hub cannot enter physical removal. Same-name rediscovery
receives a new mount, so an old provider facade cannot update identity,
diagnostic or lifecycle state through a stale pin.

Transition epochs follow the committed BeginTransition edge, not
candidate preparation or an idempotent repeated transition. During
visibility projection the candidate lifecycle is readable, but the
epoch remains committed; exact abort retains both previous facts.
The Python runtime's remaining map associates physical generations
with their provider objects and payload adapters; the native directory
owns the authoritative enumeration, publication filter/order and
recovery identity. Provider callbacks and transport/backlog ownership
remain on their existing boundary; no send or connection operation
is added to the directory. Foreign lifecycle requests return to the
existing channel owner loop.

The Portal facade converts owning row and receipt values, validates
pin/ticket correspondence, and refuses missing or divergent physical
observations rather than recreating a generation implicitly. The
standalone HubOwner and portable Python reducer remain independent
comparison paths. That transitional composition uses one native
directory, not the previous separate per-hub owner factory.

Verification: the exception-disabled channel hub driver covers
generation replacement, stale pins, committed epochs, recovery
removal refusal and owner affinity. ChannelHubDirectorySafety
uses the existing generated logical and publication relations;
the TLC harness checks mount freshness, exact mutation pins,
committed epoch and protected recovery facts with rejection mutants.
Python integration tests cover actual bootstrap, owner-loop
operations, failure rollback and existing native delivery buffers.

## Independent local-human channel composition

The independent common Resident composition owns its `HubDirectory`
as a stable value on the actual owner lane, outside the physical
`pal_native_local_channel` adapter. The currently mounted local listener
receives one move-only bare write Lease; generation observations use
its scoped read reborrow. The adapter joins OS handles and releases
that authority before the owner checks final directory retirement.
The independent serial diagnostic adapter retains its own isolated
directory. There is no concurrent-writer or additional provider
mount contract implied by this boundary. One concrete local
listener generation is declared before physical setup, registered only
after the successful libuv/socket setup, and published through the
generated hub relation and exact publication ticket. Human ingress and
presentation check that committed generation with the non-allocating
`observe(endpoint, mount)` receipt. The framed peer transport continues
to own the physical ingress/outbox state and exact reply correlation;
the separate configuration socket is not a channel endpoint.

Shutdown first withdraws publication. Only a successful physical close
with all delivery receipts accounted for can detach and erase the
generation. A failed close retains its typed failure (including on a
second close), refuses further ingress and does not report retirement.
An occupied path is neither published nor removed by a failed bind.
An unresolved generation survives destruction of the physical adapter
in the stable directory; the common owner does not report clean join
if any hub remains. No network transport or new operation permission is introduced.

The standalone actual-local-socket driver covers attach, real framed
input/reply join, exact route refusal, owner affinity, failed bind and
unsettled delivery cleanup. `LocalChannelCompositionSafety` checks the
bounded physical-receipt/publication guards using the existing generated
HubPhase; the existing exact publication and directory models remain
the separate ticket conformance evidence.

## Configured recovery endpoint in the actual common Resident

The common text composition now consumes the persisted
`channel_endpoints` configuration, rather than publishing a synthetic
endpoint name. Cold bootstrap holds the existing exclusive runtime-root
lease while the native channel configuration owner executes one
SQLite transaction. It selects the exact canonical recovery socket
binding, preserving an existing alternate endpoint ID, or inserts/
repairs the reserved wizard `socket_default` row. Its write matches
the legacy recovery declaration's fields and preserves ancillary
presentation settings and unrelated rows. A collision with a reserved
ID of a different channel kind is refused, rather than overwriting an
unrelated configuration. Missing schema, busy storage, and failed
writes are typed startup failures. The transaction does not open any
external provider, inspect credentials, or authorize delivery.

Only after successful configuration commit does the existing local
physical HubDirectory discover and publish the actual selected
identity. The socket path remains the existing fixed local recovery
path in the canonical leased runtime. Other configured active/attached
channels are not mounted by this particular common text composition;
its readiness observation explicitly reports their count alongside
the mounted recovery endpoint. This is not a complete provider graph.
The separate independent diagnostic socket driver retains its explicit
fixture identity, without a configuration-store dependency.

Private actual socket tests cover empty, custom, disabled/detached
and relocated recovery configuration, missing schema, foreign-kind
collision, and failed write. Successful rows are compared with the
independently pinned Python wizard/repository transaction; configured
but unmounted rows are preserved. The existing generated Hub lifecycle
and directory guards remain unchanged.


### Shared cold channel configuration contract

Fresh Native storage creates the legacy-compatible `channel_endpoints`
table and unique kind/binding constraint before publishing its staged
database. It verifies the empty roster through the same Native reader
used by the common Resident's recovery endpoint transaction. The
generic configuration inventory contains only typed endpoint identity,
kind, enabled and detached facts, never provider-private binding data
or presentation settings. Recovery selection then verifies the exact
local upsert fields and complete inventory within the writer transaction;
unexpected trigger writes, invalid roster facts and failed settlement
refuse rather than claiming a published channel. Unrelated rows and
their private configuration remain untouched. Configured endpoints do
not imply live transport mounts, which remain a distinct owner contract.

## Cold configured local channel admission

`configured_local_endpoint.hpp` reads the existing validated endpoint
inventory and exact selected socket bindings in one read-only SQLite
transaction under the root lease. It is distinct from
`ensure_recovery_endpoint`, which is an explicit wizard transaction.
The common independent Resident uses the declarations directly, without
an automatic configuration repair. Unsupported active providers and
ambiguous/invalid declarations refuse before normal domain startup.

The local adapter group owns one exclusive HubDirectory writer;
individual stable listener slots use synchronous borrows only. Each
slot preserves its existing Jacquard hub generation and joins its own
physical close receipt. The upper common Resident phase is unchanged.
Scope identities use disjoint slot namespaces and non-wrapping local
counters, preventing identical external request IDs or local peer
numbers from selecting a different endpoint. The configured declaration
plan and actual group route are covered by `check_local_socket_group.py`
and the native hub driver. This mounts the entire configured local
socket group, not the still-incomplete independent dynamic provider
graph.

### Configured physical provider group

A passive declaration supplies an explicit device with provider identity,
binding, delivery mode, reply target and a synchronous text admission
function. The Hub uses this device for publication, inspection and
delivery. It refuses incomplete registrations before opening listeners.
The discard provider owns the text validation and discard receipt.
A passive endpoint cannot create a human request scope.

The common independent Resident can mount the persisted local socket
roster together with the built-in passive `null` declaration, without
initializing a Python plugin host. The cold configuration projection
uses the exact endpoint identity, the canonical discard binding
`/dev/null`, and the native first-party preference reader inside the same
SQLite read transaction. An explicitly disabled null provider stays
unpublished and is counted as unmounted; malformed preferences are refused.
The built-in preference default is enabled. There must still be a human
socket, and unsupported active provider kinds remain explicit refusals.
No endpoint or plugin preference is written by configured startup.

Installed composition borrows the admitted roster during this read.
An enabled first-party `null_channel` 1.0.0 declaration with its exact
provider-manager port contributes a default passive endpoint named `null`
when there is no persisted discard endpoint. Any existing discard row,
including a disabled or detached one, suppresses the default. An unrelated
kind occupying that ID refuses the mount. A changed enablement between
roster admission and selection also refuses startup. The default counts
against group capacity and cannot satisfy the ingress requirement.
Without the installed declaration the persisted-only behavior is unchanged.
This default exists in the live directory only. A database-only reader
will see no new row, unlike the original Python plugin's startup upsert.

With the management facet installed, the same channel owner handles
`manage_plugin` for that declaration. A disabled plugin retains an
unpublished directory pin for a valid default or configured endpoint.
An individually disabled or detached endpoint has no management slot.
A temporary detach withdraws publication while retaining the pin.
Attach and reload reuse it through the Hub reconnect and publish actions.
Neither operation changes persistent settings. Enable and disable use
the first-party `plugin.enabled:null_channel` setting. The receipt exposes
the live mount separately from the preference if the write fails.
No socket is fenced to perform a passive change.

`PhysicalHubMount` owns the common mount pin and joined trace through the
existing Jacquard HubOwner. The local physical group holds one exclusive
HubDirectory Lease. Socket slots supply their actual asynchronous
transport and delivery receipts; the discard slot supplies immediate
physical readiness/join (there is no listener or file open). Only the
socket slots allocate peer scopes, parse requests and own reply routes.
All attempted providers must publish before ingress starts, and a
failure joins and retires the exact attempted group. Attempted discovery
of a pre-existing endpoint refuses without rebinding it. On successful
shutdown the stable directory is empty. The passive provider is included
in the actual configured roster diagnostics, not the human or model route.

This implements passive mounted-provider ownership for the existing
ordinary-human graph. It does not yet implement plugin-created default
row provisioning, proactive output dispatch to arbitrary providers,
external provider callbacks or the complete production plugin graph.
The user-facing recovery workflow remains separate. The updated bounded
LocalSocketGroupSafety model covers two socket slots and one passive
provider with the generated LocalResidentTextPhase and receipt guards;
the original HubPhase/Publication/Directory models verify individual
pin and lifecycle authority.

### Explicit type-erased physical adapter contract

The common local group now owns socket and explicitly registered external
`HumanPhysicalTransport` instances through the same unique slot contract.
A host-supplied `ExternalChannelFactoryPort` owns the factory lifetime
outside the slot lifetimes; each created transport is uniquely owned.
The configured declaration supplies only endpoint identity, kind and
provider. No external kind is implicitly discovered or admitted by the
standalone executable. A registered external human provider can be
mounted without a socket, or together with the configured socket and
passive discard providers.

The shared Resident receives either plain human text (classified for
control by the native resolver) or an owning normalized semantic body
(which cannot trigger slash classification). It emits typed human
presentation frames; only the socket transport converts them to its
existing wire JSON. Physical adapters own their opaque reply facts,
not History or control authority. The group checks the exact slot
namespace, route and native control classification before accepting
an admission. A bounded per-slot credit ledger distinguishes accepted
presentation bytes from actual delivery receipts; incorrect routes,
uncredited or mismatched bytes and unresolved delivery cannot settle
the hub as successfully closed. A failed transport leaves explicit
unresolved ownership rather than synthesizing a success or retry.

The actual common Resident has been exercised with a local in-memory
external adapter, including rich ingress, typed presentation, human
control, shutdown and cold restore. This is a transport contract and
injected native adapter, not yet a language facade or an automatic
dynamic provider loader. The associated bounded logical checks are
`check_local_socket_group.py` and `check_human_delivery_credit.py`;
generated relation conformance does not establish arbitrary adapter
I/O correctness.

### Queued language-provider edge

`bootstrap/queued_human_transport.hpp` separates the physical queue
contract from both the resident reducer and the language binding. One
unique transport binds each admitted input to a fresh reply handle. The
provider owns actor identity, namespaced by the mounted generation. The
64-credit limit bounds live work. Finished topics consume no capacity.
A terminal reserves credit at input admission. A confirmed busy refusal
can defer its submission within the original deadline. Unknown outcomes
settle once on isolation. No submitted operation is retried.

The six basic queue operations in `bootstrap/human_queue_import.def` open
a channel, take input, read the exact route snapshot, submit presentation,
take a receipt and close the channel. Additional bindings cover generation
replacement and the provider's optional capabilities. The optional
CPython backend translates Portal conversion/exception failures before
returning to the exception-disabled transport. The ordinary standalone
executable does not link that backend or libpython. The optional host
retains the interpreter for the adapter lifetime. Its queue calls acquire
the GIL and must be bounded; actual I/O/rendering runs on the provider's
own lane. This does not claim GIL-free language observation.

`python/pal/channel/native_physical_queue.py` is a physical facade over the
existing normalized `ChannelEnvelope` and `ResponseHandle` contracts.
It retains the private reply handle, delivers detached text or ordered
normalized text/image parts through the contract, and schedules typed
presentation on a provider lane. Physical language ABI 8 accepts a text
body or a tuple of exact `("text", value)` and
`("image", data_uri, media_type)` parts. The native HumanBody owner checks
bounded semantic framing before publication; the bound endpoint owns
vision support. Invalid framing and unsupported vision refuse before
generation submission, with safe local diagnostics. No path, external
URL fetch, artifact exposure or channel-private metadata enters the body.
The hot queue now carries an owning actor/request and monotone nonzero
64-bit reply token, never the private reply target JSON. The physical
owner detaches the exact reply facts on admission, retains their
snapshot, and validates the token both at output admission and before
rendering. Retired tokens cannot resolve even if a provider repeats a
correlation id; the native transport refuses nonmonotone input tokens.
Only an explicit local route/persistence read can obtain the original
opaque JSON, through the exact mount/request/token binding. It preserves
the existing last-user-route and Memory Review disk schemas, without
introducing authority from persisted metadata. Missing snapshots refuse
before route publication or generation. This is not a new proactive
delivery or remote execution route. Returning from enqueue is not
delivery; only the provider's render completion publishes a receipt for the exact native ticket and logical
UTF-8/frame extent. Encoding-specific wire byte counts are not inferred.
A failed render produces an explicit failure receipt. Existing concrete
endpoint code supplies its own render and lifecycle hooks; the local
fixture does not implement actual Telegram/WebSocket provider startup,
image/artifact conversion, dynamic plugin mounting or proactive delivery.
Provider methods must leave the native queue operations nonblocking.

Ordinary admission is fenced while any physical slot still reserves its
reply route. A queued next message is then pending, not a listener error.
This matters when a terminal was accepted but physical delivery has not
joined. The existing generated LocalResidentTextPhase relation and
QueuedHumanPhysicalSafety model cover bounded ordering, exact ticket and
extent, and unresolved debt. The bounded
`QueuedHumanRouteCustody` payload model separately checks nonreused
tokens, exact snapshot/admission/render authority and stale-refusal
preservation of a successor. It does not add a lifecycle state machine.

### Installed declarations gate configured external mounts

Normal configured startup now uses the native plugin roster and exact
effective preferences, observed in the same SQLite read transaction as
the channel endpoint inventory and under the retained runtime/package
lease. Each active external endpoint type must have one manifest
claimant. Disabled and pending-removal claimants remain unmounted
without requiring a factory. Enabled claimants must match the explicitly
registered physical adapter's provider identity and version. No
manifest entrypoint is passed to the importer; mismatched, ambiguous,
unknown or unavailable registrations and unresolved plugin/port
dependencies refuse before domain startup or provider callbacks.

The optional Python factory receives an explicit set of module
registrations keyed by provider, version and endpoint types. Duplicate
registry types and owners refuse. The selected adapter receives that
same version as part of its Portal open contract. This is a coherent
declaration/registration binding, not verification of arbitrary module
contents or a general dynamic plugin dependency loader. The independent
CLI can start its configured native socket with disabled external rows
present, without linking or initializing Python. Injected native fixture
factories use a separately named fixture-only source policy.

### Exact physical language owner and reusable endpoint facade

The optional language factory allocates a process-scoped, non-wrapping
cold mount ticket for every created transport. Portal open includes
that ticket; subsequent input, presentation, receipt and close
operations address only it. The language registry fences stale/duplicate
attempts with a monotonic watermark and retains unfinished cleanup by
ticket, not endpoint name. An old cleanup cannot close a replacement
instance of the same endpoint. The Native HubDirectory remains the
sole logical mount/publish/withdraw authority.

The reusable physical provider runtime and existing-endpoint adapter
live in `python/pal/channel/native_physical_provider.py` and
`native_endpoint_adapter.py`. They own physical resources only.
A provider-local asyncio lane (not the Native Resident's loop) runs
explicit startup, actual async rendering, quiesce and stop callbacks.
Startup and close are bounded cold joins; steady-state Portal methods
only transfer queue values and wake that lane. Actual delivery is
distinct from admission, including cancellation/notification failures.
A provider's accepted-credit capacity lasts until its receipt is taken.
The exclusive ingress adapter cannot silently fall back to the legacy
endpoint mailbox even if that mailbox becomes occupied. A provider
must supply an actual physical renderer and normalized actor/body
projection; this is not automatic admission of existing network
provider plugins or the full dynamic plugin graph.

The actual `pal-native` configured-human diagnostic entry can now load
its fixed optional language image on demand, rather than depending on
an embedded-driver composition. The executable owns registration and
physical transport construction; the image exposes the typed
`LanguagePortFactory` ABI and does not contain a duplicate queue or
Resident implementation. An empty selected language roster never maps
the image or libpython. Exact native physical close receipts fence
transport-object destruction, interpreter finalization and image
retirement. See the [Bootstrap language image](../bootstrap/README.md#physical-language-image-on-the-actual-native-executable).

### Resident inventory inspection

The channel owner projects hub identities and committed publication and
transport facts on its own loop. EndpointObservation omits addresses,
reply handles, provider settings and bindings. The FF operation receives
this detached projection and reads durable desired state for the selected
identities using a single parameterized SQLite query. A malformed enabled
flag affects only the matching row. Visibility and attachment always come
from the live owner. A database row cannot publish a hub.

inspect_channel_state counts all hubs including withdrawn ones.
list_channel_endpoints lists published hubs in directory order. A failed
durable read yields a degraded state report and a failed list receipt
that still carries visible rows. A provider default route only proves a
destination is available. Until a physical provider reports pairing
separately, external pairing is null with a partial diagnostic. Socket
and discard providers have explicit local pairing semantics.

inspect_channel_endpoint selects exactly one published identity on the
channel loop. A local socket slot retains a read Lease into its owned
transport. The lease is dropped before physical retirement. The detached
detail includes the socket's public path, listener state, session count
and queued input and output counts. The null sink has no ingress or
transport queue. Neither endpoint uses a separate hub retention buffer.
External endpoints retain their actual lifecycle facts. Until their
physical adapters publish section-specific observations the auth, health
and backlog sections are explicitly unavailable. A durable read failure
marks only the configuration section unavailable. Inspection performs
no probe, reconnect, user delivery or lifecycle transition.

### Active text delivery

The installed resident publishes send_channel_message via call_tool only.
NativeToolStart reserves a continuation on the owner loop before admission.
Only the endpoint name and ordinary text come from the caller. The owner
checks the published hub and obtains a default destination from the live
generation. It rejects slash commands and replies to the current websocket
peer. The null sink accepts and discards text. A reply-only endpoint without
a default refuses active delivery. The message ID identifies local admission.
Physical delivery has a separate queue ticket and receipt. An uncertain
submission requires reconciliation before any further attempt.

### Turn-bound attachments

send_channel_attachment uses only the active turn's delivery authority.
The installed channel owner reserves a callback by ticket. FF carries
the file job to a libuv worker and returns the receipt through a mailbox
Lease. The worker resolves the path, checks the regular file and hashes
it in bounded chunks. Draining waits for pending tickets. The loop
checks turn identity and the current transport again before admission.

An active socket reserves its peer, so a file uses a nonterminal frame
with the original request ID and preview credit. This leaves the terminal
reply available. An opted-in physical adapter receives the originating
route and the SHA-256 digest through the existing task attachment queue.
No default recipient is consulted. The socket protocol carries a local
path and provides no guarantee of later file immutability. The tool
reports queue acceptance and keeps the path and receipt ID in structured
output. MIME hints override the built-in common extension table.

### Single endpoint control

The installed indirect manage_channel_endpoint action uses the channel
loop and the existing Hub publication and physical cleanup contracts.
A transport restart preserves the loaded provider generation. A plugin
reload releases that generation after its endpoint receipts have joined.
An explicitly detached endpoint remains detached across plugin reloads.
Enable and disable on a running installed adapter use its ingress fence.
A busy transport retains its existing routes and refuses withdrawal.

Endpoint preferences are distinct from the provider startup preference.
FF runs the SQLite transaction and the owner consumes a typed receipt.
Activation commits first because the physical adapter reads its own
enabled and detached flags at startup. A failed mount compensates only
a preference that this invocation changed. Disable and detach withdraw
first and restore the runtime preference on a failed write. Diagnostics
identify uncertain compensation. The built-in discard sink can acquire
a durable row on its first explicit mutation. Inspection and ordinary
startup leave the implicit default unmaterialized.

### Recovery and auxiliary sockets

Recovery protection follows the exact runtime-root pal.sock binding.
A differently named socket in the same private root can be managed
independently. An idle listener keeps its instance while disabled and
refuses new peers. Enabling drains queued connections under the fence
before accepting new input. Withdrawal refuses a live peer. A restart
joins the old listener, releases its observation Lease and allocates a
new route prefix. Disabled and detached auxiliary declarations survive
cold selection without binding a socket. The ready event includes only
active listeners.

### Physical credential declaration

A physical registration can declare an exact tuple of required string
credential fields. Telegram declares only bot_token. The installed
adapter exposes names by physical ticket after successful open and
withdraws them before close. An empty JSON array means no credential
rotation support. An empty response means the ticket is unavailable.
The query accepts no credential values. It grants no write authority
and does not imply that the hub has published the endpoint.

### Credential rotation

The installed resident registers set_channel_endpoint_auth_material as
an indirect action. The owner resolves a published, attached and accepting
endpoint. For an external transport the Portal query takes its current
physical ticket and returns only the declared field names. The queue
rejects this query during active delivery. The resident checks the exact
key set, trims nonempty strings and supplies the metadata patch to the
FF channel writer. Socket and discard endpoints record just the sorted
key names and local pairing state. The default discard endpoint can
acquire a durable row. No credentials enter the tool result. The original
call arguments remain subject to the normal model history policy.

A transaction reads the row, preserves unrelated JSON, verifies the
affected row count and reads the change back before commit. An external
change reconnects the selected endpoint using its existing provider
generation. The physical provider reads its own committed configuration
when opening. A refused activation attempts restoration only if the
binding, metadata and write timestamp still match. An absent old
transport must reopen before reporting restoration. Failed or ambiguous
compensation requires reconciliation. Startup acceptance alone makes
no claim about remote account authorization. No new hub transitions
are introduced by this action.
