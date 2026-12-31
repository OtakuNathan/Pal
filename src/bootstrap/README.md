# Independent native entry

`pal-native` is the independent entry target for the resident cutover,
separate from the Python-linked differential driver and Portal extension.
The full build implements `pal-native run`, including the resident owner
graph, checkpoint recovery and the native Portal Plugin Hub. The native CLI
hands off to the executable in its own installation prefix. Use a private
runtime root while the release gates in the cutover plan remain open.

## Current installed composition

`dialogue_main.cpp` binds `make_sidecar_ports` for an installed run.
`sidecar_catalogue.cpp` admits the cold roster and each candidate tool catalogue.
`sidecar_host.cpp` owns the FF/libuv lane and dispatch directory.
`sidecar_session.hpp` owns an attachment, including startup, live contract
validation, idle probing, fault isolation and cleanup. `plugin_transport.hpp`
correlates independent Portal receipts. `peer_links.hpp` establishes and
revokes explicitly authorized peer streams. The invocation retains its
generation until settlement. The host does not import plugin modules.

The recovery socket and host capabilities can serve while optional devices
are connecting. Readiness promises no external endpoint. Each configured
device keeps its declaration even if its handshake, initialization, service
start or registration fails. Inspect the device, repair it and explicitly
attach or reload it. A healthy sibling keeps serving. The Hub does not retry
a faulted attachment in the background.

`dock_hub_phase.inc` governs enumeration, running and draining. Each
`device_mount_phase.inc` instance owns one attachment. The handshake checks
identity, Describe checks its contract, and setup starts its services.
The publication receipt makes its routes live. A withdrawal revokes access
before stop and release. The owner joins children before closing the Hub.
The Socket loop advances channel changes on receipts and remains available
during opening, fencing, closing and release. Run
`scripts/native/spec/check_dock_lifecycle.py` for the generated relations
and the composed model.

The Hub checks declarations, prepares private attachments and publishes
each ready device's routes together. Cold start, attach and reload all run the Execution
route compiler and the human command registry against candidate data. The
dialogue owner supplies the actual review and cache menu selections. The
check builds a private command table with the same built-ins, aliases, action
and interaction namespaces and menu limits as the live table. It receives
no callbacks or live session handle. The physical language image ABI is 91.
Rebuild the image with its host.

Static on-demand tools can remain dormant until first use. A device with a
dynamic projection must materialize it before publication, including when
the process is configured to sleep. Waking after idle eviction requires the advertised revisions to be restored before
releasing queued calls. An unrelated generation change keeps those views.

A candidate snapshot keeps its predecessor until the binding receipt.
Releasing the candidate rolls back its membership change. Releasing the
predecessor confirms it. In the meantime, unsolicited events and optional
peer links use the published membership. Observers join at commit. A device
cannot acquire an event receipt by posting from its own projection builder.

On a successful boot the Hub reuses the checked publication unless membership
changes or a device supplies a dynamic projection. If composition fails, the
Hub verifies the host alone, then isolates optional declarations against that
baseline. Host routes are reserved. Packaged providers and the explicitly
bound replacement precede community contributions. Two otherwise valid peers
claiming the same tool alias, canonical target, normalized command, action
or interaction at the same level are both refused.
A rejected replacement keeps its group unavailable until explicit detachment.
An invalid host catalogue still fails startup.

Inspect the rejected plugin's `load_error` and its dependents' `blocked_by`.
Repair the package, then attach it through plugin management. A conflicting
hot candidate cannot displace another published owner. A failed static
reload check retains the previous attachment, including its controls.
A rejected new dynamic attachment retires before the failure receipt.
A rejected refresh releases only the proposed view and keeps the existing
attachment. A reload that has already committed an unload still reports
that effect.

Use [the sidecar runbook](../../docs/native_sidecar_migration.md) for policy,
provider grants, packaging, offline cutover and rollback. See
[execution replacement](../../docs/native_plugin_switch.md) and
[the observer contract](../../docs/pal_core_events.md). The explicit
`--language` adapter and physical language ABI entries in the historical
cutover notes below document the comparison fixture. Use a private build
and private runtime roots for those tests.

Build the implemented entry without the Python, transport, plugin, or
provider graph:

```sh
cmake -S src -B build/native-bootstrap -G Ninja \
  -DPAL_NATIVE_BUILD_APP=OFF \
  -DPAL_NATIVE_BUILD_BOOTSTRAP=ON \
  -DPAL_NATIVE_JACQUARD_INCLUDE_DIR=<pinned Jacquard include> \
  -DPAL_NATIVE_TOMLPLUSPLUS_INCLUDE_DIR=<verified local toml++ include>
cmake --build build/native-bootstrap --target pal-native native_runtime_config_driver native_bootstrap_checkpoint_fixture
ctest --test-dir build/native-bootstrap -R 'native_(bootstrap_config|bootstrap_checkpoint|runtime_config)_test'
build/native-bootstrap/pal-native check-config --runtime-root <directory>
build/native-bootstrap/pal-native check-checkpoint --runtime-root <directory>
```

The entry reuses the actual `config::Owner` linked into the resident and
Portal extension. It reports the load code, syntax location, and known
field identifiers, never field values, raw TOML, or endpoint details.
No files are created or changed, no services or plugins are started, and
the runtime root is explicit. Exit status 0 means a clean loaded
configuration or an absent configuration with explicitly reported
defaults; 1 means a malformed/unreadable configuration or field diagnostics;
2 means invalid or unsupported command arguments. This diagnostic status is
not a change to the existing startup default policy.

The checkpoint command uses the same master-key implementation, generated
Jacquard journal and authenticated replay/restore codec as the resident.
It reports only absence, authenticated sequence, or typed refusal; it
does not print payloads, identity text, or secrets. The observation of
an empty journal uses no synthetic key and creates nothing. Existing
journal evidence without its key is refused; no migration or repair is
attempted. Authentication and structural decoding do not certify semantic
module compatibility with a future composition. The cold diagnostic is
synchronous in its own process; the existing resident FF storage lane
continues to own asynchronous runtime operations.

### Detached native recovery composition

When configuring the standalone entry with
`PAL_NATIVE_BUILD_RESIDENT_OWNER=ON`, `PAL_NATIVE_BUILD_IR=ON` and
`PAL_NATIVE_MODEL_NOEXCEPT=ON`, it also links
`pal_native_cold_restore`. This is the actual detached Memory/History
owner composition, not another implementation of the disk protocol:

1. Read the original authenticated durable journal receipt using the same
   read-only key and journal owner.
2. Admit its identity and module shell against expected typed composition
   descriptors with the existing manifest owner.
3. Restore the native Memory metadata ledger, collect the original
   reference and replay identities, and prepare/certify the native
   TurnTable and saved cut. A historical payload without a cut derives
   its closed prefix from the private table and uses the existing
   Jacquard promotion transaction.
4. Return one owning candidate (native table, ledger and CutAuthority)
   and the remaining opaque module shell. No live graph is modified.
   A refusal returns no candidate. Noncanonical historical references
   still require the explicit legacy converter; they are not dropped or
   silently normalized. Reference inventory is evidence for the enclosing
   protection contract, not file-read or execution authority.

The standalone entry exercises this same composition through an
explicit read-only command, supplied with its expected descriptor
inventory (never inferred from the checkpoint):

```sh
pal-native check-restore --runtime-root <directory> --manifest <descriptor.json>
```

For example, the private Memory-only fixture uses:

```json
{"host":"pal:resident","modules":[{"id":"memory","schema":"6","readable":["6"],"order":100}],"replay_shapes":[]}
```

The real embedding composition supplies its own descriptors, registered
replay identities and trusted model-repair image root. The diagnostic
does not select a model image directory or publish restored owners.
The actual Native host startup retains the typed recovery receipt on a
restore refusal, including recovery stage/sequence, journal outcome and
manifest's missing/extra/duplicate module identities. It does not
serialize the checkpoint body, key, raw history diagnostics or provider
credentials. This distinguishes a valid imported checkpoint with an
unsupported module roster from an authentication or history failure.

The existing explicit offline `scripts/migrate_resident_journal.py
import-v1 <private-copy-of-runtime>` converts old encrypted journal format
without removing the original recovery file. It is representation
conversion, not a declaration that the current native module graph can
take ownership of every stored module. Actual legacy ordinary-dialogue
checkpoints include Memory v6, Checklist v1 and Execution v2 even without
tool calls. Detached `check-restore` can prepare Memory against that
complete descriptor inventory. The independent ordinary human host may
explicitly declare all three modules: its passive Execution clock uses
the real native logical-state Store to prepare/install and capture the
canonical v2 semantic lifetime, input counters, turn contexts and logical
file-result/snapshot records. Ordinary admitted user input advances that
owner, expires logical snapshots and is checkpointed alongside Memory and
Checklist. The records are retained as private state, not provider input
or a file-access interface. A nonempty historical result snapshot
inventory now requires the actual passive Execution SnapshotLedger.
During detached recovery, it validates the managed-root identity,
restores all authenticated reference records, binds surviving History
turns, and disables reclamation before releasing the restore pin.
Ordinary saves must join the current table/turn stamps, physical
reference inventory and exact Execution contribution proof. Duplicate
references to one physical snapshot are allowed; conflicting content
identities or an unmanaged path are refused. Explicitly confirmed Reset
can now atomically retire the history and logical state while preserving
every physical reference. The Execution v2 nested result-snapshot payload
retains its existing `refs` array and, only when nonempty, adds the typed
`pending_retirements` array of IDs proven to belong to the retired resident
history. Unbound records are not marked for cleanup. The source table,
turn tokens and exact detached successor contribution are checked against
the reset archive before storage admission. A cold restore refuses debt
that overlaps a live History owner or lacks its physical record. Reset
and Status report any pending cleanup explicitly across restart.
Compact still refuses unresolved physical retirement. The reclamation
effect is not yet mounted; this composition grants no tool, file-content
access, capture or deletion authority. Omitting a persisted module
remains a refusal.
The installed bundle now declares this exact three-module roster too,
without a private deployment override. Its explicit cold introduction
policy recognizes only the authenticated predecessor Memory-only and
Memory+Checklist fingerprints at an explicitly readable Memory schema
(v1 through v6). Memory-only, Memory+Checklist, Memory+Execution v2,
and complete three-module historical rosters use the declared readable
schema converter rather than a Python compatibility path. The original
envelope must pass exact recorded-schema fingerprint and manifest
admission, even if it advertises the current hash. The detached successor
introduces a fresh empty Execution v2 clock, not reconstructed old
input identities or file grants. The normal next durable save rebases
onto the complete current roster; a cold start/quit alone never writes
the introduced snapshot. Explicit deployments retain their requested
manifest contract and cannot borrow the installed upgrade policy.
Existing Execution v2 state is preserved, not replaced. The actual
legacy-to-native handoff fixture now resumes ordinary dialogue and
restarts with the complete three-module checkpoint through the
manifest-free common socket as well as the explicit diagnostic path.

The detached diagnostic reports only a preparation/absence receipt, sequence, or refusal
stage; it cannot certify other modules' opaque payloads or their later
installation. The minimal entry without native Memory/IR keeps only
the original two commands.

All these targets compile with exceptions disabled. CTests launch the
real executable with deliberately invalid Python paths, using private
temporary TOML and encrypted base/delta fixtures. The rich build needs
the existing pinned owner dependencies; the Unicode tables are generated
by a build-time interpreter, not by a runtime Python service. The
standalone executable has no CPython link. The remaining runtime graph,
global restore/publication and complete startup/turn/shutdown gate are
still open; a successful check is not full resident acceptance.

### Native Memory checkpoint owner

The independent recovery composition also has a real asynchronous writer,
`MemoryCheckpoint`, using the existing FF journal lane and its exact
operation receipts. It receives the explicit deployment key and complete
expected descriptor inventory (including exactly one Memory owner);
it does not provision a key or choose a runtime root. A successful read binds the restored table identity (or authenticated
absence). A save captures the committed native cut, abandoned-compaction
diagnostic, metadata ledger, and native history revision cursor on the
owner thread. Only detached values cross to the storage lane.

The writer joins by exact operation ticket. Clean durable/no-op receipts
advance the capture cursor; failure invalidates the observation and
requires a fresh authenticated read. A stale graph cannot write against a
new observation. The native cut checkpoint facts are also consumed by the
existing Python facade through Portal, so facade bookkeeping no longer
determines the abandoned-run diagnostic.

The writer produces the Memory payload itself. For a multi-module
manifest, the enclosing composition must explicitly supply a detached
current-schema contribution from every other owner. Omitted, duplicate,
foreign, wrong-schema, empty and Memory-override contributions refuse
before submitting storage work. The journal validates the actual packed
objects and commits the complete module shell and History delta together.
The cold result carries the other modules' detached shell for their
actual restore owners; the writer never silently reuses it on a save.
Reference-bearing captures remain refused until the enclosing
result-retention contract is joined. This is native multi-module storage
composition, not yet global resident checkpoint orchestration or a
production entry point.

### Independent native ordinary-dialogue owner

The actual exception-disabled `pal_native_dialogue` library owns one
ordinary-dialogue graph (`DialogueOwner`), including ModelHostPort,
MemoryCheckpoint and the uniquely owned native History/Memory graph.
Startup consumes the existing authenticated read receipt. Absence creates
native identities and an empty graph. Existing result references require
their actual enclosing retention owner and are explicitly refused. Active
records without such references undergo restart interruption through the
native History owner; no old model or tool work is resumed.

The resident-affine embedding supplies explicit authored text,
contribution values, catalogue policy identity and timeout. The owner
opens History, compiles or reuses its committed prompt epoch, captures a
native retained projection and submits the actual FF model preparation.
Its generated `DialoguePhase` relation owns the lifecycle. The sole
outstanding operation is represented by an exact session/operation
ticket and a wake descriptor; the embedding loop watches readiness and
calls `advance`. No blocking model wait or serialized compatibility
request is needed. The producer lanes retain their own physical tickets;
a stale or foreign outer ticket cannot consume them.

An explicit user clarification before submission is published through
the native interjection transaction. The old measurement must physically
join before a new read-only measurement; only the current one may open
generation. A requested stop is latched before submission or until the
terminal model boundary. The owner accepts only a terminal ordinary text
response after physically joining its stream. Unsolicited tool or other
unsupported response kinds are refused; there is no tool surface or
automatic subsequent generation.

Closure settles or records the actual failure/interruption in History,
promotes the real closed prefix without changing the compact generation,
and submits the native incremental checkpoint. A turn reports exact
model submission extent, separate business/cleanup/persistence failures,
terminal join, memory closure and durable checkpoint receipt. Failed
persistence fences further dialogue until external recovery; it is not
automatically retried. Cold shutdown joins the model and storage owners
before reporting closure. A lost/unjoined/unknown operation never
becomes a successful terminal result.

The independent fixture uses the real library and libuv readiness only;
the fixture does not implement the turn business steps. JSON/SSE and
provider refusal, cancellation, stale measurement, unanswered active
recovery and stale journal tests run on private authenticated roots.
Formal verification uses the pinned Jacquard/TLC checker:

```sh
python scripts/native/spec/check_dialogue.py \
  --jacquard <pinned-jacquard> --jar <approved-tla2tools.jar> --output <build-dir>
```

This is an independent ordinary-dialogue composition, not the complete
production Resident/TurnProgram, tool/control/plugin lifecycle,
compact/count continuation, or Bunshin integration.

### Explicit human model/effort control

The same owner also admits explicit human control commands while Ready.
`DialogueControlInput` carries catalogue reads, settings configuration
and capture, read/write effort, switch advice and explicit confirmation.
`Controlling` is a generated DialoguePhase state. The owner consumes
the actual asynchronous ModelHost receipt; it never synchronously waits
on the Model lane or writes SQLite independently.

Once settings are configured, generation requires an observed settings
receipt and the admitted active catalogue route. The Model owner resolves
effective effort from its settings and strategy declaration, not a stale
caller override. A switch advice operation uses the retained closed
semantic history and the actual committed fixed preamble (or an explicit
cold fixed contribution); it does not mount, generate or write selection.
A compact-required or fixed-budget refusal cannot authorize selection.
Compatible advice returns a one-use confirmation ticket bound to the exact
proposal. An admitted intervening control or turn invalidates that permit.
Confirmation commits through the existing Model/SQLite selection
transaction; a failed or uncertain commit fences generation pending
a fresh settings capture. No automatic compact or resend occurs.

This is the typed domain owner, not a production slash-command parser or
channel registration. Those consumers still need the production graph
integration. Existing provider access rules remain unchanged.


### Cold catalogue binding ownership

Independent Dialogue configuration requires a complete mount and access
source for each catalogue entry. The source is an immutable configuration pin,
not a service or send permit. Candidate preparation checks the exact
endpoint/model/shape, required cold descriptor fields and replay
options against the committed catalogue contract before publication.
An invalid candidate cannot replace the generation. The existing shape
registry still validates and loads the actual SO composition when mounted;
no startup success is inferred from a descriptor alone.

Ordinary `DialogueInput` carries no mount source, URL, headers or shape
image path. After the retained History receipt is validated,
`BoundRetainedGenerate` looks up the exact catalogue
owner/generation/endpoint/digest on the Model lane and opens through
the same actual retained-generation implementation. An unavailable or
stale binding refuses before submission. Existing explicit mount calls
with a catalogue-bound source must match that immutable configuration.
Hot catalogue replacement retires old generation lookups; an exact
immutable detached source remains only a value, not current authority.

The same cold catalogue entry binds its access descriptor to the exact
mount assembly, endpoint, model, URL and shape. The independent switch
request names only the endpoint, catalogue identity and desired effort;
no access configuration or model-specific hint travels in the command.
The actual switch-advice replay pin supplies the exact owner/generation/
endpoint/digest to the one-use confirmation permit. On confirmation the
Model lane retrieves the committed access source and uses its existing
selection transaction and SO access policy. Explicit incompatible access
descriptors and foreign/stale catalogue identities refuse before the
access or settings effects. The bound model identity supplies the
semantic request hint for advice and ordinary retained preparation.

The independent owner can now call `configure_persisted` with the
trusted deployment image inventory instead of synthesizing
`HostEndpointFacts` at the embedding boundary. Its actual Model lane
reads stored endpoint rows, validates all three image descriptor
identities and compiles the selected assembly's typed cold plan.
The native catalogue compiler derives replay compatibility and commits
the complete bound mount/access/metadata candidate through the existing
publication transaction. Explicit cold secret-store setup delegates
to the existing Model owner. A native catalogue binding read supplies
the current identity for ordinary input or a human switch command.

The private independent persisted dialogue fixture exercises actual
generation through the already authorized local synthetic provider,
a human effort change and compatible explicit model selection, then
authenticated restart against the same stored settings and history.
The trusted deployment image inventory remains a startup input; the
full production Resident and extensions are not yet switched.

### Independent ordinary dialogue executable

When the exception-disabled Model, Prompt Owner, cold restore and bootstrap
targets are all built, `pal-native dialogue --runtime-root <directory>
[--deployment <manifest.json>]` links the actual DialogueOwner rather than a
driver or CPython. The root must be an existing **private/offline** runtime
directory with `pal.sqlite3` and optionally `config.toml`. It is not the
production Pal entrypoint: it supports the declared Memory-only or
Memory-and-Checklist passive state graph, not the full plugin graph.
The native host acquires the root-directory lock (older native hosts)
and the exact portable `packages/.runtime.lock` file lease before
opening any business owner, checkpoint or model deployment. The latter
excludes the Python host and offline package/configuration operations
using the existing runtime lease. The named entries must be real
directory/regular-file inodes; symlink and non-regular targets are
refused without following or waiting on them. Both descriptors remain
owned through physical shutdown, and failure releases any partial
acquisition with explicit evidence. Release never unlinks the lease
file. While holding both leases the host observes the existing
`endpoint-id-migration.json` marker relative to the leased root descriptor.
A present marker (including a symlink or non-regular entry), or an
unprovable inspection, refuses startup with typed `endpoint_migration`
evidence before opening any database, deployment, key or checkpoint.
The native host never follows, reads, repairs or removes the marker.
The offline migration owner retains its existing recovery responsibility.
This does not make the private human composition production-ready;
use only an isolated, offline runtime root. Authenticated presence/absence
and the existing durable checkpoint CAS remain authoritative.

With no `--deployment`, the independent executable binds the actual
built-in native bundle. The generated image roster comes from the same
CMake targets as the bundle install. The loaded Model Host library
must be in the build executable's own directory or its installed
executable-relative `../lib/pal-native` directory. The roster names
exactly the built-in shape, assembly and strategy images; each is
a bounded, non-symlink regular file, observed with its exact SHA-256
revision and stable file identity. This is bundle composition
provenance, not a signature or security sandbox. The bundle must
remain immutable while the process is running.

This mode uses persisted identity, the actual Memory-and-Checklist
passive owner graph, and declaration-authoritative endpoint binding.
It uses the default system CA and transport proxy policy; no provider
name or runtime database field can contribute an executable path or
choose an undeclared assembly. No model is implicitly selected.
An incomplete or unexpected bundle refuses before opening the key
or checkpoint owner. The existing authenticated Memory-only checklist
addition is supported; an unsupported checkpoint module set refuses.
A human catalogue refresh rereads the exact bundle inventory and
allows changed persisted endpoint declarations, but refuses changed
image content rather than claiming a replacement is the already
loaded version. Use explicit deployment mode for separately admitted
image replacements or custom transport policy.

With `--deployment`, the operator-provided trusted manifest is a
strict JSON object (up to 1 MiB):

- `schema`: `pal.native.dialogue.v4` for persisted endpoint image
  declarations, an explicit passive module roster and persisted identity.
  Version 3 retains the explicit endpoint-selection manifest; version 2
  remains the original Memory-only persisted-identity schema. The existing `pal_personas`
  and `user_preferences` tables are read by the native Identity
  repository/projection. A missing or invalid persona
  is a typed startup refusal, not a synthetic default.
- The original private fixture schema `pal.native.dialogue.v1` still
  accepts an explicit nonempty `system` literal. Versions 2 through 4 forbid
  that field: identity has one persisted source. No schema rewrites a
  committed frozen preamble.
- `modules` (required in v3 and v4): Memory is mandatory, Checklist
  and the passive Execution clock are optional (for example
  `["memory", "checklist", "execution"]`).
  Duplicates, unknown names and non-string entries are refused
  at deployment admission. The trusted startup declaration selects the
  live native owners, not the recovered checkpoint. Schema and restore
  order are fixed by those native owners (Memory 6 / 100, Checklist 1 /
  150, Execution 2 / 200); input order is irrelevant. Restoring a checkpoint with extra
  modules is a refusal, never a silent deletion. Explicitly selecting
  Checklist in v3 or v4 can use the existing authenticated Checklist-addition
  upgrade from a matching Memory-only checkpoint; a successful next
  checkpoint persists the new exact manifest. Earlier Memory schemas
  need the separately supported cold migration path. Checklist and
  Execution are state-only in this ordinary-text composition. Execution
  admission accepts canonical clock-only v2 state; it does not mount
  invocation or result authority. Only the existing Checklist-addition
  manifest upgrade is supported, not implicit Execution insertion into
  an older manifest.
  Bootstrap binds state-only factories into a `PassiveCheckpointPlan`;
  the published `PassiveCheckpointModules` contains unique native owners.
  Its capture and restore use the existing generated SnapshotTransaction
  receipt protocol (prepare every auxiliary owner, install into a detached
  graph, finish, then publish). The Turn Owner sees only complete typed
  contributions and module fault evidence; it does not know Checklist.
  Memory's preparation, its actual capture and the physical journal join
  stay with the Memory checkpoint owner. The auxiliary transaction never
  fabricates a Memory receipt.
- `shapes`, `assemblies`, `strategies`: arrays of
  `{identity,path,revision}` records. Paths are absolute and the actual
  Model registry validates descriptor identities and ABI. Never derive
  executable paths from stored endpoint data or untrusted manifests.
- `selections` (v1–v3): array of `{endpoint,assembly,strategy,ca,direct}`
  records binding each stored endpoint to those deployment identities.
- `transport` (v4): exact `{ca,direct}` object, replacing `selections`.
  Each enabled endpoint must already declare its logical `native_model`
  assembly/common_strategy and replay contract in persisted capabilities.
  The Model Owner resolves those names only through the trusted artifact
  registries. It rejects undeclared or unregistered images; there is no
  provider-name guessing or implicit fallback. The two selection modes
  are mutually exclusive. A v4 manifest cannot contain `selections`.
  This mode uses one explicit deployment-wide transport policy; use the
  earlier explicit form for differing per-endpoint CA/direct policy.
  The actual selected assembly owns model-specific policy and credential
  references in both modes. Moving equivalent declared endpoints from
  v3 to v4 does not change the actual native binding or replay digest.
  Adding a new replay contract to a previously undeclared endpoint is a
  separate deliberate model/configuration change, not performed by startup.

The executable reads typed configuration, existing runtime key/secret
owners and stored endpoints, publishes a complete catalogue, captures
settings and restores native history and declared passive state.
One human-authored stdin line is one ordinary dialogue turn. One resident-affine libuv loop owns both
human input readiness and the exact model/storage receipt watches.
A bounded byte mailbox accepts local input during an outstanding
receipt, and applies backpressure when full. It validates complete
UTF-8 lines in FIFO order only at the next ordinary owner boundary;
the input callback never invokes a business owner or interprets a
control. Pipe/TTY input uses polling and regular-file input uses one
libuv FS read receipt at a time. Terminal input and outstanding
reads/handles are explicitly joined before loop destruction. This is
an independent local ingress composition, not a complete production
Channel Hub. Standard output is NDJSON with ready, reply, advice,
settings, refusal/failure and explicit close events. Successful replies
are published only after join and durable checkpoint. No response is
used as a command or subsequent input.

Explicit user controls: `/think` reads effort and `/think <level>`
commits effort, `/model` lists committed endpoints,
`/model <endpoint>` reads precisely that endpoint's thinking levels without
persisting a setting, and `/model <endpoint> <level>` requests switch advice.
`/refresh_llm_endpoint` (aliases `/refresh_llm_endpoints` and `/llm_refresh`,
also accepted as `/model refresh`) reloads the trusted model deployment and
persisted catalogue without changing the active model/effort.
`/confirm` consumes the current
one-use advice ticket, `/compact` requests explicit
compaction, `/reset` offers a one-use 60-second reset confirmation,
`/reset confirm <request_id>` consumes it, and `/quit` closes.
The reset offer is bound to the exact durable checkpoint and epoch,
invalidated by other human input, and cannot be triggered by model
output. Reopening the same current offer renews its lifetime. Fresh
authenticated absence returns an already-empty receipt. A confirmed
durable reset prepares a new native auxiliary graph and uses the
existing native reset storage transaction; only the verified durable
successor permits Memory/auxiliary publication. The next ordinary turn
uses the newly read cold identity and no retired history. If the
checkpoint committed but archive publication failed, the CLI reports
the committed sequence and failed readiness, closes the graph, and
the next startup must join archive debt before admitting another turn.
The independent host uses the same UTC default for local archive
operations.

Compact-required advice can grant a
separate explicit portable-handoff confirmation, not direct selection.
No implicit compact, retry or selection. Unknown slash commands are
refused, and no model tool surface exists. All business lifecycle
mutations remain within the existing generated DialoguePhase and
Model/History owners; input readiness uses its own generated
DialogueIngressPhase.

This entrypoint provides a real ordinary-text process integration gate,
not production replacement, auto-compact, execution, extension
registration or full channel lifecycle acceptance.

The idle native Dialogue owner also exposes a read-only compact source
capture. It obtains the current typed cut and epoch, exact resident-owned
sealed fixed preamble, and frozen complete closed L spans; a capture-time
successor contains that same preamble followed by R only. The new native
proof uses the cut identity and exact sealed range/header validation,
not compatibility JSON spelling hashes. The legacy source/successor
adapter still exists for its separate facade. Captured data supplies no
run, provider submission, archive staging, or install authority.
The source must be revalidated against the same cut/epoch and immutable
message and record-header facts; R must be recaptured for installation.
An empty/summary-only L, partial/active cut or missing fixed preamble
refuses. Actual compact execution, durable archive and atomic install
remain separate composition gates.

The independent Memory checkpoint owner now also stages a closed native
compact source through the existing FF archive slot. It accepts only a
current READY run/candidate on its observed table and exact cut/generation
with matching native frozen message and record-header proof. Archive rows
are projected/redacted by the existing archive owner codec, using the
runtime's conversation-history directory and explicit timezone. No Prompt
owner dependency or facade JSON preamble is introduced. Journal read/save,
archive stage and close mutually exclude outstanding receipts. The joined
receipt distinguishes physical transport and durable archive status;
a successful stage returns exact source/run/candidate/checkpoint/header
evidence only on a committed, successful durable receipt. Failed or
unknown extent never supplies that evidence. It remains detached evidence,
not an install permit; the later resident transaction must revalidate its
current run and source. Staging does not alter the history, checkpoint or
daily archive publication. Install and checkpoint-bound reconciliation
remain separate required composition steps.

The Memory owner now supports installation of a validated ordinary-text
compact candidate using the existing continuity document validator. Its
digest binds the specific validated candidate to the READY run. The owner
retains its own successful archive stage evidence; a caller cannot supply
a substitute stage receipt to install. It verifies current cut, source
proof and candidate again, refuses result/artifact reference-bearing or
active graphs, prepares the native typed seed and unchanged physical R,
prepares the metadata ledger and reserves the cut. Table and generated
run/cut publication and metadata swap occur in one non-awaiting owner
section. In-memory installation, partial invariant failure and actual
checkpoint admission/join remain different facts. The caller must fence
generation until the durable save receipt is joined.

Native Prompt generation and read-only switch advice explicitly include
the existing cached L-owned continuity projection exactly once, after
the fixed preamble and before R. This closes the omission previously
hidden by the Python summary contribution. Ordinary settled projection
still excludes the summary record itself, and existing legacy seed
projection behavior remains unchanged. No provider-specific strategy is
implemented in the common Prompt owner.

The private fixture supplies a valid text checkpoint document directly,
stages the real archive, installs/joins the real encrypted checkpoint,
restarts and performs another actual ordinary model request containing
only the one compacted continuity seed and the new user message.
Provider generation of the compact candidate, native opaque compact
install and checkpoint-bound archive reconciliation are not yet composed.

The native Memory checkpoint owner now derives archive membership directly
from its exact joined table-key/cut observation, without serializing the
checkpoint or using a facade JSON index. Native current-format restore
retains an independent key baseline until the next successful save.
Synthesized legacy cuts/upgraded snapshots do not authorize reconciliation.
The storage producer checks its exact authenticated journal cursor/head
and retains the existing shared core-directory fence through archive
effects. A stale/unauthenticated head refuses before archive mutation;
busy remains a not-applied retryable observation. The physical transport,
checkpoint guard (including release) and archive reconciliation receipt
are separate. A failed archive effect retains its real partial result;
no implicit retry or successful empty result.

The current-only archive stage initializes the existing done-layout
marker only for a strictly fresh archive with no prior daily directory,
outbox record, migration staging/backup/cursor evidence, or incomplete
marker. Atomic no-replace marker publication and fsync precede current
range staging. Existing daily-layout markers are rechecked; older/
ambiguous layouts and legacy staged records are explicit refusals,
not a portable fallback. Legacy archive stage APIs retain their old
contract for separately selected cold migration. This does not permit
concurrent independent Compact owners: the embedding runtime must still
own the root exclusively for a complete stage/install sequence. The
journal head fence protects cooperating journal writers during each
checkpoint-bound reconciliation.

The actual native private fixture joins compaction save, exercises a
competing journal writer and the stale-head refusal, reobserves the
authenticated checkpoint, joins an injected calendar failure and then
an explicit successful archive reconciliation. The resulting four daily
rows occur once, the outbox is gone, repeated reconciliation leaves
bytes unchanged, and the native summary still resumes ordinary dialogue.

#### Explicit semantic Compact on the native dialogue owner

The actual independent `pal-native dialogue` process accepts an explicit
human `/compact [timezone]` command (UTC default in this standalone
entrypoint). This handler does not create a user turn or expose a tool
to the model. The generated DialoguePhase owns the complete operation:
committed catalogue binding, selected SO strategy, retained sealed L
preparation, one model opening, observation, physical join, native
candidate validation, encrypted archive stage, atomic table/cut/metadata
installation, durable checkpoint join and authenticated reconciliation.
Each physical operation supplies exactly one FF/Portal or storage ticket
and the outer libuv consumer joins that exact receipt. No other turn,
settings update, source capture or shutdown can overtake the operation.

Unsupported strategy, empty/summary-only history and invalid candidate
are explicit refusals. A pre-install rejection after physical model join
closes its compact run without changing the checkpoint. An uncertain or
failed archive/install/save/reconciliation has separate typed evidence
and fences the owner; it is not reported as a successful compact. In
particular an archive reconciliation can carry an OK low-level status
while its stage reports an incomplete calendar/legacy/membership
transaction. The owner requires the actual complete stage and clean
storage/transport receipts, not just that status.

Current native startup also joins the archive reconciliation of the exact
authenticated restored checkpoint before declaring Ready. An incomplete
archive receipt refuses startup and remains available for diagnosis; after
the obstruction is resolved, a new startup reconciles the same retained
archive task without regenerating a model response. Synthesized/upgraded
legacy cut paths do not gain this native archive authority.

The independent actual process fixture performs a failed candidate,
successful compact, restart, summary-only refusal, another turn, second
compact and second restart. It checks old continuity once on the second
compact request, new continuity once on the next turn, and four unique
archive message IDs (calendar headers excluded). A separate actual owner
fixture obstructs the calendar after stage/installation but before
reconciliation, proves the checkpoint was committed and archive retained,
proves restart refusal while the obstruction remains, and then proves
successful recovery and continued ordinary dialogue after the obstruction
is removed. Neither fixture uses Python business orchestration.
This is still ordinary human dialogue/semantic checkpoint acceptance,
not opaque-window execution, autonomous compaction, or full production
resident cutover.

The same standalone `/compact` command now also consumes an opaque-window
strategy selected by the committed SO. It retains a separate model
attempt identity and submission credit, joins each actual physical
carrier, and never publishes a candidate before the model program has
validated the successor count and retired its attempt. An exact cached
count can settle without an extra physical stream. A failure joins the
carrier and explicitly settles the model attempt before returning to
Ready; an uncertain or unjoined attempt fences the owner. Semantic and
opaque candidates are distinct typed values. Both use the same archive
stage, run/cut transaction, metadata ledger, encrypted checkpoint and
recovery pipeline. Opaque candidate digest binds the exact detached
Replay IR (including bound marker, opaque output and route), and the
Memory install recomputes it against the same READY/staged archive
identity. The model result materialization is model-owned; Memory does
not construct a provider request or acquire model credentials.

The actual standalone opaque fixture loads a test-only loopback assembly
that explicitly declares opaque compact, normal shape SO, normal access
mechanism and common strategy. It completes two compacts over three
processes and handles both a submitted HTTP 429 and a successor-count
refusal without implicit resubmission or history mutation. An explicit
retry after 429 reuses the exact joined source count. The subsequent
wire retains the installed opaque window exactly once, suppresses
retired assistant history, and preserves the currently selected effort.
Standalone Responses windows retain developer messages and matched
function calls and outputs in provider order across restart and repeated
compaction. These items are replay data and never enter tool dispatch.
An empty encrypted block or an unmatched function call fails admission
before installation. The previous checkpoint remains usable.
An incompatible cross-shape switch returns compact-required advice
without contacting the target (direct selection is not confirmable). Actual `/think high` after the first
opaque compact survives subsequent compaction and restart. Four original
daily message IDs are archived exactly once. This is a private fixture
of the native owner lifecycle, not an official provider network test or
production resident admission.

The human model control can now separately confirm a portable handoff.
The exact ticket binds the target catalogue and measured history budget;
ordinary direct confirmation cannot consume it. Before any request,
Dialogue reobserves the actual durable source selection. It compacts
through the still-selected source model using semantic continuity even
if that assembly ordinarily chooses opaque compaction. A summary-only
closed epoch is allowed only on this route, including a restored cold
preamble and an empty original-message archive batch. The target
binding is carried into the exact semantic generation seed and checked
again before submission. The model owner still supplies the mechanism;
Dialogue does not choose a wire shape or reassemble provider requests.

Only a joined, installed, durably saved and archive-reconciled candidate
enables fresh target advice. Selection uses the original expected
active endpoint CAS and the exact fresh target binding/effort. Failure
before compact leaves the old history and source selection. Failure
after durable compact retains the new history, separately reports the
failed selection and never overwrites a competing settings edit.
Standalone loopback tests exercise actual Responses-to-Completion
handoff from restored opaque history, submitted provider refusal,
explicit retry, settings conflict after submission and target replay
across restart. No new tool surface or live activation.

### Persisted native Identity and fixed prompt

Version 2 composes the existing native Identity repository and
ProjectionOwner at independent startup. The only identity operations
are reads; no defaults or profile edits are installed. The detached
current profile supplies the first cold epoch, while the existing
native table retains ownership of every committed preamble. A warm
turn does not read the database or copy system/persona bodies.
A human Compact reads a prospective profile, and only a confirmed
successful native compact receipt adopts that next-epoch candidate.
Profile reads here are synchronous cold/control operations using the
existing SQLite service; async resident integration is not claimed.

A direct model switch uses the current fixed pin and does not read the
pending profile. Only explicit confirmation of a compact-required
handoff loads the prospective profile. The old source seal is unaffected;
fresh target assessment after durable compact uses the prospective
fixed body, and a target whose new fixed prompt no longer fits refuses
selection without rolling back the compact checkpoint. The cold advice
path and actual cold PromptPlan preparation share one native layout and
renderer. A direct C++ test compares their exact sealed message records
and verifies that the read-only projection never publishes a preamble.

The private semantic-compact fixture exercises a changed persisted
persona, a failed compact, continued warm dialogue, successful compact,
and restart. A malformed pending persona does not gate direct compatible
model switching; an explicit compact refuses it before provider submit.
The Responses-to-Completion handoff fixture checks refreshed target
persona and a target fixed-budget overflow after durable compact.
Existing opaque replay keeps its shape-owned suppression of plaintext
fixed instructions; adopting a new profile in a purely opaque provider
window is not verified as a provider-visible refresh by these tests.

### Exact opaque fixed successor

Normal explicit Compact now supplies the prospective fixed identity
batch to the readonly capture when using persisted identity. Source
capture still uses the original committed preamble. The model owner
retains and verifies that fixed-only successor independently of L,
and counts it together with the new opaque window. Unchanged fixed
items may be suppressed by the Responses shape, whereas changed fixed
items must remain in the measured successor. The private fixture checks
the exact count input against the real next generation prefix including
restart and failure followed by explicit retry. This verifies changed
persona visibility on the same opaque shape when the accepted profile
is unchanged after Compact; durable retention of a prospective profile
when the DB is edited between Compact and the next cold turn is still
a separate persistence obligation.

### Durable next-epoch preamble ownership

The persisted-identity v2 route prepares the exact next-epoch fixed
instructions using the committed source stamp. The same native planner
constructs their baseline. The next batch is retained separately from
the actual compact source and, for opaque mode, is the fixed input
that the model program verifies. Once the actual candidate is accepted,
the archive-stage receipt retains the fixed candidate until installation.

History commits the next preamble within the compact summary record's
existing prompt-context metadata. The table/cut/ledger transaction and
authenticated checkpoint own its publication. No separate profile file
or mutable copy acts as authority. Restore recovers the summary's pin
before any new turn. A restored warm pin needs no profile-body read;
a malformed pending row is a refusal for a future explicit compact,
not for an ordinary warm turn. Target reassessment after a portable
handoff uses the committed preamble. The original v1 fixture and legacy
cold checkpoints without this pin continue using their existing
cold author supply.

Loopback tests now modify the identity database between durable compact
and the first new turn/restart, including malformed data. The warm
shape wire still uses the exact counted/committed fixed instructions.
This supersedes the pending persistence limitation in the preceding
opaque successor section, for the independent v2 composition.

### Typed human control/session composition

The independent entry now links `pal_native_human_session` rather than
implementing the ordinary turn and slash command transactions in the
stdin/NDJSON adapter. The session takes an explicit trusted human-line
value, with its own bounded input validation. It publishes the manual built-in commands through the existing native
Control RouteRegistry and uses
typed slot identity. It owns the display-side one-use confirmation
ticket; actual advice, model selection, effort, compact and memory
authority remain in the existing Dialogue and model owners.

The session returns a typed variant, including the actual model
control, compact, handoff and turn receipts. Refused control attempts
retain their original control receipt/fault evidence. The CLI owns
only presentation, its local input readiness and physical receipt
join adapter. The joiner is an erased native interface for the exact
owner receipt; the synchronous owner borrow is scoped to the call.
It does not introduce another provider/runtime orchestration route.

HumanSessionPhase is generated from Jacquard. It admits consumption
only after actual identity preparation/initialization and built-in
route publication. A second consume or close during an outstanding
call is refused; shutdown withdraws the exact mounted route set.
The direct native driver uses the same library with a distinct test
joiner and probes recursive entry while real receipts are pending.
It checks one-use advice, stale confirmation invalidation, unknown
and invalid control input, effort failure evidence and close. Both
the direct and CLI loopback tests return a literal slash-looking
assistant response without any effect on the actual selected effort.

This is the ordinary human control/session boundary of the independent
native composition. It is not the production channel adapter, plugin
route-registration lifecycle or general model/tool dispatch.

### Native side questions and private tool rounds

The independent human control registry includes `/btw <question>`.
The resident uses the ordinary frozen tool definitions and tool choice,
including on cold start. Only the private user tail carries the read-only
instruction. It captures the exact committed prompt epoch and ordinary closed
history selection, retains the existing immutable L batches, and seals
a separate active input containing the side question. The cold fixed
prompt uses the same epoch renderer without publishing a preamble.
No side record is opened in the main table. The captured selection
and epoch remain pinned even if the ordinary turn subsequently commits;
the retained model receipt must match that original capture.

The side request uses a separate logical scope and explicitly typed
`GenerationPurpose::side_question`; continuation strategies do not
remember its response as a conversation parent. Semantic Compact also
carries its existing explicit distinct purpose. A separate native owner
slot, generated SideQuestionPhase, exact ticket and FF model port join
the independent stream. Model usage snapshots carry a ledger revision:
the observer accepts only newer snapshots, so interleaved receipts
cannot rewind the aggregate. Missing accounting remains explicit.

After a physical model join, a sealed call batch can enter the generated
Tools phase. The private input asks the model to limit itself to inspection.
Both direct and indirect tools use ordinary routing and authorization. The
read-only instruction is guidance, so a model that ignores it can perform
an otherwise authorized change. Side reads discard delivery custody and cannot authorize
a full overwrite in the main conversation. Each continuation measures the pinned
prefix plus the private question, assistant calls and ordered results.
The limit is eight tool batches and 32 calls in total. Tool-free hosts,
isolated text generation and transformations retain text-only admission.

An ordinary turn can advance while the side slot is active. A side reply,
refusal or interruption has no history publication, checkpoint or
auto-retry credit. Exclusive control, compaction and shutdown remain
fenced while the side operation is outstanding. DialoguePhase retains
the ordinary Save gate; DialogueTransientSafety and
DialogueParallelSideSafety check the generated side relation and the
product with the ordinary relation, respectively.

The human session now supplies a scoped `HumanSideIngress` during
the ordinary text receipt join. Both serial and concurrent side
openings share one bound request recipe; the concurrent entry checks
the admitted human scope and exact side-command grammar without
reentering the general human command dispatcher or querying another
model route. Warm recipes retain no fixed author text; only a cold
opening holds the detached author bodies. The actual DialogueOwner
owns capture, admission, independent stream and receipt settlement.

The private local socket now admits a side question from the same or another
peer while an ordinary text receipt is outstanding. Each operation has its own
request ID and preview prefix. A peer serializes physical writes through
one outbox, including terminal batches from concurrent operations.
Independent libuv receipt watches advance the two owner slots outside
callbacks. Either terminal can be delivered first. If the ordinary
turn completes while the side is active, its reply is published
immediately; the adapter detaches only the side physical watch and
then rejoins the same owner ticket and fd. No provider request is
resubmitted. Status observes the two slots, and an explicit interrupt
targets the ordinary ticket when present, otherwise the remaining
side ticket. A disconnected peer does not retarget or cancel a
submitted operation. New ordinary requests and exclusive controls
remain queued until the side settles. Commands already behind a peer
head cannot overtake it. LocalParallelReplySafety checks distinct
routes, exact terminals, watch detachment and stop/queue credit.

The original read-only plugin/tool context is outside this composition.
No model output can enter the human command namespace.

### Cold ordinary-dialogue configuration admission

The existing immutable local TOML Owner now exposes a typed
`dialogue()` receipt. It admits the five ordinary-session scalars
(output fallback, minimum margin, output-recovery limit, request and
compact deadlines) once, before identity, key provisioning or graph
construction. Deadlines are finite positive uint32 millisecond values;
the session receives them in that unit and does not re-read or
reinterpret configuration on Compact or handoff. Missing TOML retains
the explicit default policy. Malformed, unreadable and invalid values
retain their distinct refusal reasons; the CLI reports only field
identifiers, code and syntax coordinates, not configuration contents.
The legacy general configuration loader and its defaults are unchanged.

### Ordinary-session host composition

The same native session library now exports a resident-affine
`HumanDialogueHost` composition. It owns the canonical runtime-root
lock, native session and DialogueOwner. A startup factory returns an
owning host only after authentic restore, identity preparation, model
settings and catalogue receipts, selected route observation and manual
control mount have completed. Refusal retains its typed startup stage,
available domain receipt and actual cleanup result. No model responses
are submitted as human inputs.

The host delegates the existing exact business joins to the embedding's
local join adapter. It does not add another state machine: the existing
generated DialoguePhase and HumanSessionPhase govern admission and close.
Close withdraws controls, joins the underlying owners and only then
releases the root lock. A close during an outstanding human call refuses
without destroying the graph; after clean close the same root may be
opened again. The embedding owns the host's lifetime on its owner
thread. The CLI retains only libuv input/receipt watching and NDJSON
presentation, not runtime-root or startup business ownership.

The direct native fixture links this same composition and exercises a
missing deployment, a late image admission failure, root lock contention,
foreign-thread refusal, reentrant close/consume refusal, actual dialogue
and durable recovery after a clean close. This does not compose the
production plugin/channel graph or change the legacy activation.

### Explicit native installation component

The native bootstrap build also provides an aggregate target and an
explicit CMake installation component. It does not install as part of
a default CMake install, Python wheel, service setup or runtime
activation:

```sh
cmake --build <native-build> --target pal-native-bundle
cmake --install <native-build> --config Release \
  --prefix <private-install-directory> --component NativeBootstrap
<private-install-directory>/bin/pal-native --help
```

The diagnostic build installs only the corresponding executable and
any required native recovery dependency. With the ordinary-dialogue
composition enabled, the same component includes the versioned IR and
Model Host shared libraries and the nine production shape/assembly/
strategy images in `lib/pal-native`. No fixture images or CPython
extension are installed. The executable resolves those libraries
relative to its own location; module libraries use their existing
relative dependency paths. The rich `pal-native` target itself also
depends on that complete image roster; a direct build cannot omit a
declared assembly. The same generated CMake roster supplies the installed
image registry in manifest-free dialogue mode; explicit
deployment manifests remain supported for custom image paths. The
installer does not select endpoint policy, modify runtime data, or
provision credentials. System dependencies (libuv, OpenSSL, SQLite,
libcurl, etc.) must be available on the destination system. This is a
relocatable native artifact, not a self-contained cross-platform SDK.

The CTest `native_bootstrap_bundle_test` stages this component under a
private build directory, renames it, then checks the relocated entry,
exact image inventory and read-only configuration inspection with
loader/Python path overrides removed, and checks the common socket entry
only when its Resident owner is compiled. The installed common-loop
fixture starts both real local listeners without a deployment manifest,
exercises live identity/control queries, held image revision refusal,
ordinary and transient generation, endpoint refresh, model/effort
selection, checkpoint and restart. No Python interpreter or plugin
execution surface is mounted. Ordinary CLI fixtures can also
test an installed image set via `PAL_NATIVE_MODEL_BUILD=<prefix>/lib/pal-native`
and `PAL_NATIVE_DIALOGUE_CLI=<prefix>/bin/pal-native`. The native ordinary
dialogue bundle does not replace the production `pal run` command.

Multi-module Compact uses the same explicit contribution contract.
Both semantic and opaque install accept the other owners' current
detached contributions, validate the exact module set and packed
objects before publishing the table/cut, and move that prepared
set into the subsequent durable save. An omitted or malformed
contribution does not consume the staged archive or alter live
History. Actual storage failure after publication still fences
the enclosing graph until authenticated recovery.

### Scoped human envelope and delivery

The independent host now accepts a `HumanEnvelope` and returns a
`HumanDelivery` carrying exactly the same opaque scope/request pair,
including typed failure replies. The admitted channel adapter allocates
these identifiers and owns the actual protocol reply target; zero
identifiers are refused and callers must not reuse scopes across
different actor/connection lifetimes. The stdin adapter allocates one
scope and increasing request identifiers without changing the existing
NDJSON presentation.

The resident uses the mount and opaque source to compare a selection
with a pending permit, independently of the fresh reply handle. An invalid
click leaves the permit intact. Scope, actor, request and private destination
stay outside the model request. The standalone synchronous host retains
its own connection policy. Source checks are runtime payload guards.

This is the actual host's typed boundary, not a production socket
adapter, replay/deduplication ledger, or general channel outbox.

### Private local socket channel

`pal-native dialogue-socket --runtime-root <private-directory>
[--deployment <manifest.json>]` starts the same independent human graph and accepts the
existing local TTY protocol (four-byte big-endian length and MessagePack).
The explicit user-owned root must not grant group/other access; the socket
is created with mode 0600. Binding never replaces an existing path, and
normal shutdown unlinks only the identity actually bound by this adapter.
SIGINT/SIGTERM stop admission at the next completed human operation.

The listener, up to eight peers, their bounded frame ingress (1 MiB text
plus framing overhead), and exact FF receipt watches use one libuv loop.
Per-peer input order is preserved; eligible peers are selected round-robin
at human operation boundaries. The legacy socket request ID is adapter
state; only normalized text and the admitted scope enter HumanDialogueHost.
The same typed receipt presentation drives stdin and the socket terminal
frames. Local model/reset offers cannot be consumed by another connection.
Each peer owns at most one bounded physical output wave. A terminal
batch is bounded to 16 MiB + 64 KiB of wire bytes; at most 64 KiB of
already admitted preview wire bytes may precede it. Admission is
separate from physical delivery: a per-peer libuv poll/timer advances
nonblocking writes in bounded slices on the same resident loop, with
the original five-second physical delivery deadline. A peer with an
occupied outbox cannot admit its next request; other peers continue.
Actual failure diagnostics distinguish refused admission from accepted
physical failure and retain exact route, bytes written/total and
system/cleanup codes. They never resubmit the generation or redirect
a reply to a replacement peer. Normal shutdown drains or explicitly
settles every accepted batch, then physically joins the handles.

The listener reuses the generated DialogueIngressPhase; its bounded
peer, scope, business route, multiple peer outboxes and physical close
abstraction is checked by LocalHumanSocketSafety. Each outbox uses the
generated SocketOutboxPhase and SocketOutboxSafety, including partial
write success, lost-receipt and premature-close mutants. Physical
frame validation, slow-peer isolation, timeouts, actual model/Memory
receipt and OS handle lifecycle are integration obligations.
The adapter supports ordinary text and built-in human controls, not
attachments, active sends, application-level delivery acknowledgement/
recovery, generic plugin controls, or the full production Channel Hub.
The physical receipt describes local socket writes, not user receipt.
For ordinary socket turns, the published endpoint streaming capability
selects stream mode. Model receipts deliver text deltas to the exact
outstanding human route, never to a new connection. A preview is optional:
after its first busy or size refusal, previewing stops for that turn.
The accepted text prefix is bounded and checked against canonical terminal
text. The terminal batch supplies only the remaining suffix; it may seal
an ongoing preview wave without rewinding the physical cursor or extending
its deadline. Its admission waits for the real model and durable Memory
receipt. Preview delivery is not generation success, and early failure is
reported separately from terminal delivery failure. A nonstreaming endpoint
and the stdin adapter retain terminal-only presentation. The state safety
models check same-scope preview admission, terminal-once sealing, monotone
physical progress and exact receipt conservation; text-prefix equality
and actual wire delivery remain runtime obligations.


### Ordinary human boundary interruption

The private local TTY accepts `/interrupt` from a separate authorized
connection while an ordinary generation owns a receipt ticket. A bounded
adapter-side scan classifies only a human FIFO head with the existing
Native command lexer. An ordinary head is retained as a detached value;
later requests on that connection cannot overtake it. The current turn's
reply scope and the control request's scope/ID are separate. The control
path calls the existing owner-affine `DialogueOwner::stop` with the exact
outstanding prepare/open/observe/join ticket. Receipt watches now only
report readiness and physically join; advancing the owner and handling
the stop occur outside libuv callbacks. Accepting the request is not
completion of the model operation. The owner stops at its existing safe
boundary, joins the actual model stream, records interrupted closure and
commits the checkpoint. No new previews after acceptance; the original
request receives a truthful cancelled terminal after settlement. A clean,
durably recorded interruption uses the legacy TTY `llm_error(interrupted)`
and `llm_done(interrupted)` frames; a model, cleanup or persistence failure
retains its failure evidence instead. There is no resend or automatic
subsequent generation.

An idle `/interrupt` reports that no active turn exists. A peer already
owning the active reply is serialized through its one outbox, and its
queued commands stay ordered. Compact/control/checkpoint operations
are not cancelled by this narrow ordinary-turn admission. SIGTERM/SIGINT
retain their existing drain-and-close behavior. This is not generalized
asynchronous plugin control. The bounded LocalHumanSocketSafety model
now checks independent interrupt admission, exact stop target and no
overlapping peer output; FIFO and actual model settlement are tested
through the production-shaped private local adapter.


### Read-only native human status

The built-in human `/status` command observes the actual DialogueOwner
phase and active ordinary/side turn count without transitioning the owner,
starting a model operation or reading private history. Endpoint and
effort are the last valid observations from the native settings
receipts, never a second settings authority. If that evidence is
invalidated, the fields are unavailable. The independent host presents the actual Model Owner ledger with the
explicit scope `joined_human_model_submissions`. Ordinary replies,
manual semantic Compact, and the actual opaque Compact submission
record model usage only after their exact physical join. Opaque
count/describe/successor carriers are not generation submissions.
A successful model response can be counted even if its summary
candidate is refused by History. A proven failed provider attempt is
recorded separately from a logical request failure; unproven submission
does not invent a provider attempt. The status view is the most recent
accepted owner snapshot, not another accounting authority. Keepalive,
pre-open refusals and streams abandoned during exceptional teardown
are outside this scope. An accounting failure invalidates that
observation for the rest of the process epoch, even after a later
successful join; it is reported separately from physical join and any
prior turn failure.

Any private TTY peer with a fresh request ID may query status while a receipt is
outstanding. It shares the existing bounded independent human reply
route with the explicitly allowed interrupt command; the read-only
branch neither calls stop nor changes the active presentation.
Other input stays FIFO. Status counts complete valid ordinary input
frames already buffered by the local adapter (including each retained
decoded head), excluding control frames and unreceived kernel bytes.
This is an observed local queue, not a global production mailbox.
Stdin has no decoded queue count and reports it as unobserved. The
existing per-scope confirmation retirement policy for idle control
admission remains unchanged. No model output can trigger status.


### Native human catalogue refresh

The actual owning HumanDialogueHost retains a typed model deployment
source and the initial resident composition. Each spelling
(`/refresh_llm_endpoint`, its two legacy aliases, or `/model refresh`) reads
the same trusted manifest (bounded regular file, no FIFO wait), validates
unchanged identity source and passive module roster, and submits the new
inventory through the existing FF ModelControl receipt. Both
explicit and declaration-authoritative model bindings reuse the
same actual persisted catalogue compiler.

Host SO ABI 141 adds a human-bound catalogue refresh transaction.
The current active/observed selection and effective effort must match
their durable settings before admission, the candidate must contain
that active endpoint and admit the same effort, and the existing
catalogue preparation must accept the replay compatibility of every
retained ID. These guards do not repair or write settings. The existing
catalogue publication owns retirement of old transports/keepalive and
the exact generation commit. The new generation and preserved selection
are returned together after a final read-only settings guard. A
prepublication refusal retains the old generation; readiness is
reported only when its actual selection still agrees. A postpublication
failure retains the published-generation evidence and refuses further
ordinary operations, rather than claiming rollback. The human
controller updates its pin from the exact receipt and never changes
frozen History during refresh. A new model/shape strategy which
requires a different replay contract still needs the existing handoff
or offline replacement. Actual local human input alone can trigger the
control; model output never enters this namespace.

### Read-only persisted identity inspection

The independent identity-capable bootstrap accepts
`pal-native identity show --runtime-root <dir> [--json]`. When the
exact offline runtime lease is acquired, this is a read-only inspection
of the configured database, not a live refresh request. The native
identity repository opens with read-only authority
and reads a coherent pair; the existing profile decoder and owner
prepare the detached snapshot. No default provisioning or preference
write is permitted through this connection. The independently running
human host uses this same read-only binding for the cold candidate and
explicit Compact. The committed prompt epoch remains History-owned.
Missing, malformed, or invalid-UTF-8 data yields a typed refusal rather
than partial success. The detached JSON state preserves the legacy
profile fields and opaque preference values; the success result exactly
matches the legacy offline JSON contract with activation `on_start`.
If the lease is busy, the CLI instead requests the actual resident
projection through the local configuration contract below; it never
reads persisted data as a fallback for a failed live request.

### Native human command catalogue

The private human Control Owner's `/control` command returns the names,
actual invocation syntax and descriptions of its mounted built-in commands.
One constexpr declaration supplies both route publication and the catalogue
presentation; every returned command and its declared aliases are checked
against the exact admitted mount and slot. Aliases share the canonical
command's slot and do not create separate catalogue entries. This is not a
list of model tools or a plugin discovery API.

The resident, model, memory, review and cache-reminder declarations now
have separate Native mount identities. The complete selected roster is
published by one batch generation CAS in the existing generated mount
relation, and the exact roster is withdrawn together at session close.
Optional declarations have no route or catalogue row unless their domain
was selected. The slot-indexed declaration table checks the exact domain
mount on all ordinary and immediate control dispatches; it does not
reinterpret a route from another mount. Catalogue presentation retains its
existing canonical order, aliases and public status shape. This is the
bounded native domain roster, not arbitrary plugin callback publication.
The existing session scope and pending-confirmation retirement semantics are
unchanged. Both the private stdin and local socket presentation paths consume
the typed receipt. The common Resident uses the same native declaration
and validates the same route catalogue, including the connected native
side-question route.
The same declaration now specifies the typed ingress disposition for
each mounted command. On the common loop, the retained Human session
resolves the actual committed RouteRegistry mount/slot and returns an
owning control plan under the exact host graph loan. Status, interrupt,
quit and side-question ingress no longer have an independent string
routing table in the channel. An immediate peer route revalidates that
resolution just before admission; deferred eligibility is only a hint.
Unknown or malformed slash requests remain controls and never fall
through to generation. The independent diagnostic socket uses the
same fixed declarations for its immediate eligibility classification.
The synchronous panel also retires the domain reset offer before delivery.
Displaying the catalogue does not submit a model request,
change selection or add a message to History. Production plugin command
catalogue composition remains a separate integration requirement.

### Existing local resident configuration protocol

The independent `dialogue-socket` and common `dialogue-resident-socket` hosts publish the existing
`data/control/config.sock` protocol inside the private owner-only
runtime directory. The retained `pal identity show/refresh` and
`pal control status` CLIs select this endpoint through the shared
runtime lease. The independent executable now implements the same three
human commands directly:

```sh
pal-native identity show --runtime-root <directory> [--json] [--timeout-seconds <seconds>]
pal-native identity refresh --runtime-root <directory> [--json] [--timeout-seconds <seconds>]
pal-native control status --runtime-root <directory> [--json] [--timeout-seconds <seconds>]
```

It acquires the exact offline lease or observes genuine lease contention.
Offline refresh and control inspection refuse; offline identity
inspection uses the native storage owner. On contention, the client
requires the private user-owned root, owned non-symlink data/control
directories, a private Unix-domain socket and same-user peer credentials.
The cold one-shot process has a single monotonic deadline, strict
bounded frame and correlation validation, and consumes one exact
response. Once any request bytes are sent, loss of the terminal receipt
reports unknown extent; the caller must inspect owner state before
retrying. There is no resend, database fallback, TCP path, request from
model output or arbitrary method parameter.

The closed typed method set admits only the three exact,
argument-free operations: identity.inspect, identity.refresh and
control.inspect. They use the same
MessagePack length framing, physical peer/outbox join and generated
ingress/outbox phase relations as the local TTY adapter, but a distinct
listener, parser, typed request and reply correlation field. A
configuration frame cannot become a human turn; no arbitrary method
routing, tool callback or TCP fallback is installed. An unexpected
existing socket path is refused and preserved.

Control inspection consumes one committed native RouteRegistry snapshot.
It reports the sorted command names, canonical command count and alias
count from its actual published roster, with no callback materialization
or dispatch. The private human composition reports only its own mounted
commands, not an invented production plugin graph. Its owner-affine
inspection is available during the same scoped receipt join; a foreign
thread or closed session cannot observe the registry through this port.

The installed native composition also exposes the human-only
`plugins.inspect` configuration port (`pal-native plugins inspect
--runtime-root <directory> --json`). It owns the exact declarations
observed under the startup root/package admission; desired settings
and observed dependency metadata are explicitly a `startup_snapshot`,
not an assertion of current attachment. A separate `current` roster
(`declaration_scope: joined_read`) comes from the read-only installed
declaration observer on an FF/libuv work lane. The exact configuration
lease spans the worker receipt; runtime/package identity is checked at
admission and again before publication. A failed observation is a typed
refusal, never a reply using the cold roster. The same read-only
declaration reader supplies Memory-provider admission without repeating
its storage logic. Its separate `native_bindings` rows describe the actual checklist-state,
cache-control and Memory-review facets. A Memory provider attachment
or retirement is reflected only after its actual lineage/membership
receipt joins, including declarations added since startup. An enabled
but unsupported or disabled declaration does not produce a binding.
The report does not represent whole-plugin attachment, import an
entrypoint, expose a model tool, accept operation arguments or assert
that the complete production plugin graph is mounted. Offline
manifest inspection remains `check-plugin-roster`.

Identity requests enter the same persisted IdentitySource used by
the dialogue and Compact paths. One read-only FF/libuv storage lane
owns the SQLite connection and its publication, protected by the
existing Lease owner cell. Inspect reads its current projection;
explicit Refresh publishes a new projection from the coherent
repository. Cold startup and Compact capture use a single combined
refresh-and-prompt receipt, not two independently interleavable reads.
The lane reuses the generated exact async receipt slot. The resident
joins only the admitted receipt's notification fd while its libuv loop
continues transport processing; steady-state SQLite work does not
execute on the resident thread. A contended database read refuses
with SQLite busy evidence. A failed notification watch physically
joins the producer and reports the transport and any observed storage
receipt without retry. Both commands can be serviced during the exact
scoped model receipt join without changing the active turn or captured
Compact candidate. Only an actual committed prompt epoch selects the new
identity text. The fixture-only explicit-system deployment has no
persisted identity owner and reports the operation unavailable.

Inspect and refresh share the lossless profile JSON projection with
offline identity inspection. Where a valid opaque JSON value exceeds
the MessagePack integer domain, the live response reports that its
projection is available but the response is unrepresentable; no numeric
rounding or claim of database rollback occurs. Offline JSON inspection
continues to preserve those values exactly.

When two local listeners share one libuv loop, retiring a peer can
physically deliver another peer's readiness or join the exact model
watch. Owner-side ready observations recheck both listeners before
sleeping and recheck the joined watch before running the loop again.
The existing ingress/outbox topology remains generated; no transport
callback invokes a business owner. Shutdown joins both listeners and
their accepted outputs before releasing the runtime lease.

The bounded IdentityConfigurationSafety model reuses HumanSessionPhase;
it checks trusted refresh publication, refusal of invalid projection,
exact observation and preservation of the committed/captured prompt
epoch. Actual local RPC and provider-wire tests verify the runtime
guards and original CLI behavior separately. Other configuration
operations, complete plugin composition and production entrypoint
remain cutover requirements.

### Read-only persisted model inventory

The full independent build implements the cold administration command

```sh
pal-native llm list --runtime-root <directory> [--all] [--json]
```

It opens the existing database with SQLite read-only access and takes a
single snapshot of the current endpoint schema, all persisted native
declarations and the active setting. The endpoint row decoder and settings
read operation are the same implementations used by the native Model
owner, not an ORM or separate database schema. The existing migration
marker is observed before and after the snapshot; no migration is
attempted and no exclusive runtime lock is created.

The output preserves the legacy command's public table and JSON field
contract, including disabled filtering, stable order, an absent or
disabled active identity and opaque catalogue JSON with wide integers.
Auth references and credentials are never projected. Missing/migrating
schemas, invalid native declarations and database read failures refuse
without emitting a partial inventory. Unlike the legacy initializer,
the inspector does not create missing schema. It validates the existing
native data-only declaration, not the full legacy provider-policy checks
or actual image loadability. The production Python CLI and the complete
configuration-write/migration owner remain cutover requirements.

### Independent offline L3 inventory

```sh
pal-native memory inspect [sqlite_vec_l3] --runtime-root <offline-directory> [--json]
pal-native memory providers --runtime-root <offline-directory> [--json]
```

The established offline SQLite Memory provider's catalogue, counts and
configuration identity are read natively without loading Python or a
vector extension and without contacting an embedding provider. The
output is the existing offline JSON state (`activation=on_start`,
`mounted=false`, `source=offline_storage`), not a claim that a
resident has bound or checked an embedding service.

The exact offline runtime lease excludes an active host. One read-only
catalogue transaction captures the committed head, published generation
and provider binding; a missing, retired, collected or foreign binding
refuses rather than inferring a fallback. The generation's existing
shared `readers.lock` is held while its SQLite read transaction
captures the active fact/case counts, topics, embedding states,
retryable counts and five recent active-document embedding failures.
The catalogue and generation file identities remain scoped; symlinks,
missing files, unexpected schema and conflicting locks refuse, with no
partial output. No generation or index is created, repaired or
published.

The embedding identity is only the configured identity, preserving the
legacy fingerprint's URL normalization, order, revision and Unicode
serialization. The optional embedding migration journal retains its
existing public field projection and exact opaque JSON number lexemes.
Malformed or duplicate-key journals refuse. Partial migration state
can be inspected, not resumed. An unrelated LLM configuration marker
or irrelevant scalar does not block this read. Other providers,
live inspection, swap/index mutation, embedding I/O and the rest of the
Memory service lifecycle remain separate owner contracts.

### Fresh native storage initialization

For a new private directory containing no runtime state:

```sh
pal-native init-storage --runtime-root <new-private-directory>
```

This is a cold schema/defaults preparation step, not the full legacy
setup wizard. It creates the shared endpoint, runtime-setting, persona,
preference, plugin-bundle and channel-endpoint tables using their existing
durable columns and identity constraints, then delegates identity defaults to the existing
native identity owner. It validates the optional existing TOML configuration,
the completed empty endpoint catalogue, plugin configuration and channel
configuration. No endpoint, credential, model, checkpoint, plugin or OS
service is provisioned or activated.

The root must be owned by the caller and inaccessible to group/other
users; it may contain an ordinary explicit `config.toml` and only the
existing runtime package lease file. The native/legacy root lease and
endpoint migration fence exclude active hosts. Existing databases,
checkpoint state, credential files, plugin packages, or interrupted
initialization staging entries refuse without replacement. The runtime
lease directory/file may be created, but their inodes are not removed.

A new mode-0600 SQLite file is prepared in an exclusively created
private staging directory. All schema and identity operations finish
before publication, and no unsettled SQLite sidecar is allowed. The
file is synced and published using a same-directory-filesystem
non-replacing hard link, then the root directory is synced; cleanup
settlement is reported separately. A failed preparation never publishes
an empty or partial database. An interrupted attempt can leave
`.native-storage-initializing`; that entry must be inspected offline
rather than silently deleted, and a retry refuses it. A post-publication
failure reports its durable extent rather than assuming absence.

After initialization, the independent bundle supports an unselected
model state and can use the explicit endpoint-declaration insertion
operation and initial model selection (or manual selection through the
resident). The actual common Resident can then initialize its fixed local
recovery channel and join the first dialogue and checkpoint without a
Python provisioning step. Legacy storage migration and
the rest of the production setup lifecycle remain distinct gates.

### Cold plugin configuration observation

```sh
pal-native check-plugin-configuration --runtime-root <directory>
```

The cold configuration reader observes first-party explicit enabled
preferences and third-party persisted bundle declarations in one
read-only SQLite snapshot. An explicit null preference means use the
manifest default, not disabled. An old database without the bundle table
is distinguished from a present empty table. The fresh Native storage
initializer uses this same reader before publication. Invalid types,
duplicate identities, missing required columns and read errors refuse.
The receipt contains only identities, versions and enabled preferences;
no entrypoints, filesystem paths, opaque configuration, or prior
attachment flags are read. It does not discover, import, attach or
activate any plugin, imply a live registry, or certify the full
production owner graph.

### Offline plugin declaration inventory

```sh
pal-native check-plugin-roster --runtime-root <offline-directory>
```

The Native roster reader joins the persisted preference snapshot and
bounded installed TOML declarations under the existing offline root
lease. It observes first-party overrides, installed and retained
third-party enabled preferences, removal records, required plugins and
ports, and the deterministic dependency relation. Missing dependencies
and persisted rows without a manifest remain explicit. Invalid files,
duplicate identities, cycles and ambiguous retained enable declarations
refuse. Entry points are checked for presence but are not returned,
imported or invoked; no opaque plugin configuration is projected. The
dependency order is observational only, not an activation plan or proof
of a bound port. This command does not mount any extension.

### Explicit offline endpoint declaration insertion

```sh
pal-native llm add --declaration <row.json> --runtime-root <offline-directory> [--set-active]
```

The explicit file is one JSON object with exactly the fields from
`include/pal_native/endpoint_catalog_fields.def`. Nullable fields take
JSON null; booleans and integers take their native JSON types. The
`*_blob` fields take JSON arrays or objects, not double-encoded strings.
Use canonical, unique modality and effort lists and an explicit
`capabilities_blob.native_model` declaration with logical image names.
Opaque discovery JSON retains its exact numeric lexemes. The input is a
bounded regular file, without duplicate keys at any depth.

This is the native persisted catalogue's **insert-only** cold operation,
not the legacy flag-based setup wizard or an endpoint replacement
operation. It requires the full actual model bundle, established schema,
exact runtime lease and absence of a pending endpoint migration.

Before opening a write transaction, the native configuration owner
admits the ordinary dialogue configuration, observes the executable's
trusted image roster, and passes the exact parsed candidate to the
Model Host's offline declaration compiler. This is the same policy
compiler, descriptor validator and shape/strategy identity validation
as runtime startup. It does not mount a service, configure a credential
owner or make a provider request. The offline inspector returns a
move-only admission value for persistence; the raw row parser cannot
authorize insertion. Unknown logical names, incompatible model policy,
unsupported capabilities, effort vocabulary and output capacity refuse
before a database mutation. The surrounding command re-observes the
trusted images before accepting the value. The image roster remains
trusted deployment configuration, not a sandbox for untrusted SOs.

Within SQLite the existing catalogue is validated, one row is
inserted, and the full catalogue readback and absence of write side
effects are checked before commit. Duplicate endpoint identity is
refused, even for identical input. Without explicit initial selection,
active selection, effort settings and credential material remain unchanged. The receipt certifies
descriptor admission for this candidate and durable insertion, not
mounted service admission, credentials, provider reachability or
permission to modify an existing endpoint. Full catalogue publication,
actual access and binding are still checked at startup/refresh.

The optional `--set-active` applies only to first selection. The offline
owner verifies no authenticated resident checkpoint and a genuinely
absent role runtime under its lifecycle exclusion, then creates a
move-only initial-selection admission for the exact enabled candidate.
The writer checks that no active selection exists inside BEGIN
IMMEDIATE. It inserts the declaration and active setting in one
transaction, verifies both exact readback and the complete catalogue,
and rejects any unexpected write count. Disabled candidates, retained
history, existing active selection, uncertain evidence or a pending
role cutover refuse without partial insertion. This is not a bypass
for cross-model history or Compact: use the existing human model
selection flow for a configured session. Effort and secrets remain
unchanged.
Legacy wizard defaults, custom explicit-deployment insertion, credential
provisioning and live configuration mutation remain separate cutover work. The explicit
offline replacement operation is described below.


### Read-only endpoint replacement preparation

```sh
pal llm check-replacement --declaration <complete-row.json> --runtime-root <offline-directory>
```

This command also has the direct `pal-native` entry. It holds the
existing offline runtime lease, validates the exact source catalogue row
and successor through the actual installed Model/Shape/Strategy image
compiler, and observes the authenticated resident checkpoint if the
original route would change. The result is a detached observation, not
a storage admission or a mutation. It never submits generation,
provisions secrets, rewrites the journal or activates the candidate.

The receipt reports whether the route changed, whether resident history
was checked, the authenticated journal sequence and conflicting endpoint
identities. Changes to origin, effort support, loss of a previously
supported effort level, and removal of an old replay alias are checked;
the last affects only that removed alias unless the primary origin also
changes. Old noncanonical but readable effort markers and opaque replay
bindings are retained as historical dependency evidence. Errors reading
the journal or unknown Memory schemas refuse the observation. A separate
role database with unresolved links, failed role-store observation or
unverified quiescence is reported as `role_history_unverified`. The
status is `observed` or `blocked`, never permission to perform a
replacement. The replacement transaction below repeats this observation
under its own lease.

The offline command uses the device-owned
[endpoint usage adapter](../plugins/endpoint_usage.hpp) even when no
device process is running. The bundled workflow implementation owns
its storage layout, archive cutover marker, database inspection and
lifecycle lock. A route-changing write holds the adapter through the
catalogue transaction. It rechecks absence under the same lock when
the initial read found no role store.

When a separate role store exists, the read-only Native command can
observe its passive route dependencies under the lifecycle exclusion.
`role_history_checked` certifies only the content observation, and
`role_conflicts` contains affected endpoint identities. It authenticates
v8 role checkpoint envelopes, verifies runtime snapshot identity,
retained Memory bindings, nonterminal assignment references and typed
artifact digests. Separately, `role_quiescence` records passive evidence
that the existing local role store is stopped, live or unverified.
Published Manager entries (including stale entries) and an unresolved
archive-cutover marker refuse rather than being probed or removed. On
Linux, the recorded process-group birth and local process observations
are checked; elsewhere any existing group remains unverified. No
process is started, stopped, or connected to.

### Explicit offline endpoint replacement

```sh
pal llm replace --declaration <complete-row.json> --runtime-root <offline-directory>
```

For an unbound legacy endpoint, use the same commands with
`--first-binding <binding.json>` in place of `--declaration`. Supply
exactly `endpoint_id`, the expected `wire_shape`, and the explicit
`native_model` object. The offline owner reads the current row under
its lease, requires the same shape and an absent binding, and adds the
single field without decoding and rewriting unrelated values. This
preserves opaque numeric lexemes and keeps credential references out
of the input file. Full declarations still require exact preservation
of the previous fields on first binding. The model service compiles the explicit
successor against the installed images. It treats the primary identity
and every old replay alias as affected and requires the usual resident
and role history checks. An explicit null, malformed declaration or
unavailable old image never qualifies as a missing key. Regular startup
still requires a declared binding. No image is inferred at request time.

Replacement requires an existing exact endpoint identity. It never
renames provider/model identity or inserts an absent row. The Native
owner repeats declaration admission, image observation and the relevant
retained-history checks within this invocation, then constructs a
move-only checked replacement value. A previous diagnostic result is
not a write capability. When the wire route changes, an existing role
store requires compatible authenticated history and passive evidence of
quiescence. When absent, absence is rechecked under the same existing
independent lifecycle exclusion lock. The lock remains held through
settlement in both cases. This does not run or manage role processes.
Same-route changes do not require that role-history check.

The actual SQLite writer uses one BEGIN IMMEDIATE transaction and
compares the exact source declaration to the current row before
updating. Complete readback and total-change verification reject trigger
side effects or a stale source. The old creation timestamp, unrelated
rows, active selection, effort settings and stored credential material
are retained. Success follows the actual commit and cleanup receipt;
uncertain or failed settlement is never reported as applied. The
legacy flag-based wizard, credential provisioning and live mutation are
still separate work.

### Explicit offline endpoint presentation update

```sh
pal-native llm update <endpoint-id> --runtime-root <offline-directory> \
  --display-name "Display name" --notes "Purpose" --priority 5
```

At least one field is required. `--clear-display-name` and `--clear-notes`
explicitly write SQL NULL, distinct from omission or empty strings. Priority
is a signed integer and changes inventory ordering. The operation changes
only those three presentation/ordering fields and the row's update
timestamp. It holds the existing offline runtime/package lease and endpoint
migration fence, uses the persisted catalogue schema validator and one
SQLite writer transaction, rejects extra trigger effects, and verifies the
complete expected inventory before committing. It neither opens model
images nor changes the wire declaration, stored active selection, effort,
or credential material. A missing endpoint is a refusal, not an insert.

This is the native counterpart to the presentation-only subset of the
existing legacy endpoint upsert. Wire/identity/access/strategy replacement
still requires the corresponding complete history and replay compatibility
transaction; those fields are not admitted by this command. The existing
insert and delete commands retain their contracts.

### Explicit offline endpoint removal

The full independent build also implements

```sh
pal-native llm delete <endpoint-id> --runtime-root <offline-directory>
```

Unlike the old live-capable Python CLI, this standalone mutation requires
the exact existing offline runtime lease and refuses a pending endpoint
migration. It does not remove a live model generation or call an
extension. The existing native persisted inventory and settings reader
validate the source within the same SQLite BEGIN IMMEDIATE transaction.
Deletion removes exactly one endpoint and its per-endpoint thinking
setting, and clears the active identity only when it names that endpoint
after the established whitespace normalization. It never selects a
replacement or reads/writes the credential store. SQLite foreign-key
enforcement matches the original repository. The transaction uses the
same explicit commit/rollback settlement as Model settings; errors
include the observed durable extent and any cleanup failure. A success
acknowledgement is emitted only after commit and lease release.

This preserves the durable semantics of the legacy command for the
supported canonical configurations, not the still-unimplemented live
configuration-write owner.

### Explicit unselected-model resident state

A clean settings capture may observe no active endpoint, including a
catalogue with no enabled entries. This is an admitted human control
state, not a failed startup or permission to infer a default.
The independent resident opens its control and configuration surfaces.
Ordinary input is refused before opening any turn, mutating History,
or issuing a provider request. Model and effort status do not invent an
effective identity. A human can list or refresh the catalogue and
explicitly confirm an admitted model selection. Refresh compares the
exact observed absence against the current durable setting and keeps
selection absent; a competing external writer causes a typed refusal.
A real selection uses the existing exact advice, access and selection
commit path. A warm history remains intact; if the target requires a
Compact handoff but there is no active source, there is no fabricated
handoff permission. No automatic fallback is selected.

The existing HumanSessionPhase and selection-commit topology remain
unchanged. UnselectedModelSafety extends the generated human phase to
verify bounded selection/refresh/ordinary-admission properties. Actual
private process tests exercise empty catalogue startup, failed and
successful refresh, explicit selection, warm restore, competing
persistent setting changes, and the local socket human surface.

### Resident-owned read-only Memory inspection

The actual ordinary-human host admits a dedicated native FF storage lane
before publishing its complete local configuration port. It has no
embedding provider invocation or mutation authority. The original local
configuration protocol now accepts `memory.providers` (no parameters) and
`memory.inspect` (no parameters or the exact `sqlite_vec_l3` name).
The host transfers a fresh scoped descriptor from its existing root lease
and an immutable configuration value to that lane. The real catalogue
and generation SQLite snapshot, physical reader lease, inventory and
public migration view are produced by the shared existing L3 owner,
not reread by the client. A roster query observes only the committed
binding. It does not open the generation or migration report. The FF
inspection worker allows SQLite up to 250 ms of busy waiting for this
read during concurrent recovery. Sustained contention returns the
catalogue failure with its SQLite code. Direct admission checks on the
owner thread retain a zero busy timeout.

The real native host supplies this full ConfigurationPort to every
scoped ordinary-text/control receipt join. During an outstanding model
stream the libuv loop may service the same admitted read-only queries,
without a different session-local configuration owner, a new model
request, or an implicit change in the busy configuration-write policy.
The exact FF receipt is joined before its result is published; close
joins the storage lane before releasing the runtime lease. Native
`pal-native memory inspect/providers --runtime-root <directory> --json`
uses the existing configuration socket if the runtime is owned; it never
falls back to offline inspection after a live query refusal. The existing
Python CLI talks to the same protocol. The standalone offline inventory
command retains its established result.

The ordinary-dialogue composition has no active embedding/plugin provider
mounted. The live observation explicitly says `mounted:false`,
`read_only:true`, `source:resident_storage`, with the real persisted
generation. Provider roster reports a committed storage provider separately
from a null active provider. No provider health or tool capability is
fabricated. In-range migration diagnostics are typed local wire values;
unrepresentable wide numeric values refuse instead of rounding. This is an
actual native read-only Memory configuration service, not the remaining
full active Memory/provider/plugin graph or production `pal run`.

The existing human `memory swap-status <job-id>` command now uses the
same Native directory and FF inventory lane. Its typed query reaches
the shared durable swap-job decoder on a single read-only catalogue
snapshot, returning the actual job, committed generation and provider.
It does not initialize missing schema, launch, resume or mark a job
as running. The independent composition has no swap runner, so the
runtime-only `running` fact is false. The status/activation/state
projection matches the existing human contract, including error exit
status for jobs carrying an error. Invalid identity, missing/corrupt
job and out-of-range persisted integer values refuse with unapplied
extent. Normal reads may join during an active model stream; private
job facts do not enter model IR. The public Python CLI may hand this
command directly to the exact installed native executable. A stopped
runtime or unavailable live socket refuses without portable fallback.
The existing `memory swap-cancel <job-id>` is also mounted as an
idle human-only durable pause operation. This composition has no swap
worker to cancel; the resident root lease and exact scoped catalogue
transaction own the admitted local job. The shared C++ job operation
changes only paused/error and the row timestamp, never the phase,
source/candidate, generation head or provider identity. Terminal jobs
are a no-op. Dreaming-owned jobs refuse rather than crossing that
owner boundary. The response uses the actual joined pause receipt,
including committed or uncertain extent on a storage/cleanup fault;
a paused job retains the legacy error status and exit code. The
transitional selected manager joins its exact worker first and uses
this same durable pause operation instead of load/mutate/save.
Actual managed generation runner composition remains a separate gate.

### Native configuration directory and graph withdrawal

The actual HumanDialogueHost publishes its declared Identity, Control,
Model and Memory configuration domains together, after their real native
owners have been admitted. The configuration wire-method inventory is
one closed declaration. The directory binds the exact names, contracts
and payload tokens through the existing native ModuleRoster and
PortRoster, rather than inferring a handler from a model or Python
object. It refuses an incomplete or duplicate declaration. Actual
queries and typed cache settings commands acquire an owning, move-only
configuration lease containing the directory identity, module generation,
binding and work token; owner-local settlement uses the existing
ModuleBackground relation. A foreign or moved-from token cannot settle
another operation.

The native host uses this same directory during ordinary, side and
idle configuration receipt joins. A new human operation is refused
while configuration owns work; read-only configuration can still use
the full native port during an active model stream. Before closing
anything, the host checks that both the configuration roster and actual
DialogueOwner can retire. It can refuse a reentrant close of an
otherwise idle human session whose configuration call is still joined.
Only then does it withdraw the whole configuration roster, close
physical domain owners and release the root lease. An incomplete
physical close cannot reopen ingress. This publishes actual native
configuration facets, not a fabricated active embedding provider or a
generic plugin/tool execution surface.

### Independent offline cache policy configuration

The local human offline command uses the same persisted settings owner as
ModelHost, with a closed typed cache configuration patch:

```sh
pal-native core cache-reminder show --runtime-root <offline-directory> --json
pal-native core cache-reminder configure --runtime-root <offline-directory> --no-enabled --lead-seconds 45 --json
```

The four fixed keys are observed in one snapshot. Show uses a read-only
SQLite connection. Configure validates the whole patch before acquiring
the runtime lease, then commits and captures the actual storage values in
one SnapshotCommand. The legacy whitespace, boolean, default, minimum
and Unicode decimal conversion policy is owned in C++; arbitrary-width
legacy integers remain canonical decimal lexemes instead of entering the
wire numeric domain. The integer parser matches the pinned Unicode 15.1
and default 4300-digit Python oracle limits. Explicit invalid patches,
failed SQLite transactions, incomplete migrations and occupied runtime
leases refuse. Neither provider nor model image is opened. Output matches
the legacy offline state and on_start activation contract. A busy runtime lease selects the closed local configuration socket
rather than allowing a competing database write. A failed socket
request never falls back to persisted storage.

The same C++ policy is also used by the loaded native ModelHost Portal
`cache_configuration` operation. That adapter submits the fixed
SnapshotCommand through the existing Model FF lane and projects the
receipt without Python field-level decisions. Required default Native
startup now admits the cache configuration declaration and actual
method; the detached offline tool and current attached reminder plugin
use the same policy. Host ABI 148 admits the same typed cache configuration command in
the asynchronous ModelControlInput/Result variant. The independent
resident local configuration socket and both CLI clients use this
command through the existing Dialogue Control receipt. The fixed
cache patch never enters a model/tool invocation. The independent
host explicitly refuses during a human exchange instead of reentering
a pending Dialogue ticket. The settings-only comparison graph and
the unmounted economic keep-alive mode report `activation: on_start`
and `timer_owner: not_mounted`. The installed estimated Reminder
mode reports live activation and its actual mounted timer owner;
the settings write is durable and immediately observable. Arbitrary-width values remain supported
offline; local MsgPack presentation has the existing bounded integer
domain and refuses unrepresentable values, preserving commit extent.
The actual installed estimated timer and the separate economic
keep-alive obligation are described below.

The trusted human command registry also declares
`/cache_policy [reminder|keep-alive]`. No arguments produce the
same coherent read; one exact policy name produces the same typed
persisted patch, through the existing generated human Catalogue
continuation and Model Control lane. Malformed arguments refuse
without issuing a command. The joined receipt confirms the storage
extent and requested mode; settings and observation presentation are
shared with the configuration socket. It reports actual timer
mounting explicitly, not a live paid keep-alive promise. This
command is never a model tool or part of the frozen prompt.

For actual installed composition, an exact enabled first-party
`cache_reminder` declaration selects both the human command and the
two live configuration methods. A missing or disabled declaration
publishes none of them. An enabled but incompatible declaration
refuses startup. The fixed comparison graph continues to expose the
settings-only fixture. Offline settings remain supported in either
case; active configuration cannot fall back to an offline write.
The exact installed declaration also selects the estimated Reminder
owner, while the fixed comparison graph retains its settings-only
behavior.

### Scoped human confirmation lifecycle

The ordinary human session uses the native `PendingControls` registry
for its model-selection and reset drafts. Its detached payload binds the
exact registry token to a domain ticket and human scope. The existing
Jacquard pending-control relation authorizes direct selection, compact
confirmation or generic reset entry, and retires the token before the
domain call. Scope changes, other commands/input and closing retire
unconsumed drafts. Actual domain ticket validation, reset expiry and
storage/model commit remain with the corresponding owner; model output
cannot enter this human command namespace. This is the existing
independent human composition, not a generic plugin control host.

### Public native launch boundary

On the development tree, the public Python CLI parses the `run` flags before
importing business modules. Native intent (explicit native flag, installed
bundle, or installed transitional native extension) selects only
`<installation scripts directory>/pal-native run --runtime-root <root>`
and replaces the launcher process. No PATH search, extension import,
Python business composition, pilot matrix, or fallback occurs in this
branch. The already implemented shared-syntax configuration commands use
the same installation selection: a transitional extension without its
standalone executable is a failure, not permission to import a portable
configuration Owner. A genuinely portable installation still keeps
its existing commands. The legacy flag-based add and other unported
configuration operations remain cutover debt.
The full independent executable accepts `run`. The private
`dialogue` and `dialogue-socket` fixtures remain separate commands. Python rollback requires
a separate legacy installation and an offline journal transfer. The
transitional mixed comparison fixture has its own isolated test entry.

### Native local human hub publication

The local human socket is composed through the shared native
`pal_native_local_channel` library and the common channel HubDirectory.
Physical setup and reply delivery remain in the scoped framed adapter;
the resident composition owns the directory on its owner lane. The
local adapter receives a unique bare Lease rather than owning that
directory. It preserves exact publication and retirement generation
evidence and releases its authority before the resident checks drain. Startup reports a typed hub-stage refusal if
physical setup or publication fails. On close, publication is withdrawn
before joining OS handles; a failed join/pending delivery receipt
cannot erase the generation or reopen admission. Final close refuses
if the stable directory still contains a generation. The distinct
configuration socket still serves only its closed typed query contract.

### Separate ordinary preparation and submit boundary

The actual ordinary-human DialogueOwner joins its read-only ModelHost
preparation and retains the bound opening, then returns `DialoguePrepared`
with an exact owner/session/sequence ticket, not an FD or provider
submission. The caller explicitly consumes it with `submit(ticket)`.
The Jacquard Prepared state has no direct provider admission except this
one-use operation. A foreign, stale, wrong-operation or consumed ticket
cannot submit, interrupt or alter the successor. The owner revalidates
the retained History selection before transferring the bound opening.
An explicit user clarification while that receipt is outstanding
consumes the old receipt and starts only a new read-only measurement;
the new R receives a fresh permit. A latched interrupt closes without
submitting, including at this boundary. The actual CLI/socket consumer
joins the FF receipt then consumes this typed preparation in its turn
flow; it can observe one already-buffered human immediate control before
submission. Side-question handling and model-private strategy remain
separate. This is an actual domain effect boundary, not yet the complete
common Resident TurnProgram integration.

### Ordinary draft acceptance and closure receipts

A successfully joined ordinary human text generation returns an exact
`DialogueDraft` ticket, with the response still private in the
DialogueOwner. `accept(ticket)` validates and consumes that receipt,
reobserves the retained History projection, then publishes the sealed text
to the active record. A stop latched before acceptance discards the draft;
the already submitted provider/usage receipt remains true. Failure and
cancellation paths also return an explicit `DialogueCloseReady` receipt,
but without accepted text. After successful acceptance that receipt carries
the owning immutable response (actual RAM publication), not a checkpoint
claim. Only `close_turn(ticket)` closes the record, promotes the closed
prefix and admits the actual FF journal save. Its physical save ticket is
joined independently. An accepted answer cannot be cancelled or accepted
again at this close boundary. Terminal failure diagnostics preserve
`history_accepted` independently of persistence and provider extent.
The actual human consumer follows these distinct domain boundaries;
none of the draft/close operations is reachable from model-authored
commands. The common full Resident TurnProgram consumer is still separate
integration work.

### Ordinary opening before prompt preparation

`begin(DialogueInput)` now publishes the actual user opening record
and advances the resident's passive logical-turn observation, then
returns a distinct `DialogueOpened` receipt. No Prompt epoch or Model
lane measurement has been started by that return. Only
`preflight(ticket)` consumes the exact opening receipt and enters
native Prompt preparation. Clarification at the opening boundary is
committed to R before its first measurement; cancellation consumes
the receipt and closes without preparing or submitting a model
request. The cold cancellation path requires no fabricated fixed
preamble. Failure and stale/foreign receipt handling use the same
existing closure and Jacquard ownership contracts.

The initial opening receipt describes RAM publication, not durability.
The persistent Open effect can now explicitly consume it via
`checkpoint_opening(ticket)` before preflight. This captures the actual
active history/cut and passive owner contributions into the native
journal with the existing admission stage. It joins the physical save
receipt and returns a fresh opening ticket with a typed
`DialogueOpeningPoint`: a real sequence/change receipt or the actual
storage or capture failure. A local refusal never invents an FF wait.
The settled phase cannot be used to checkpoint admission twice.
Interrupt during the save is latched until the real join and closes
the record without model work. The independent closure-only human
fixture can still consume the RAM boundary directly; the common
persistent Resident effect must select the actual admission point.
After actual acceptance, `seal_round(ticket)` uses the same
point-save path with stage `round`. It retains the immutable accepted
response and the active history record until an exact native save join.
The new close ticket carries the true round point even when persistence
degrades; failed or cancelled unaccepted drafts cannot seal a round.
The round ticket is one-use and does not close, promote or submit
another model request. The intended direct Resident consumer can
therefore present the accepted answer after sealing and close separately.
Neither this operation nor an owning answer pin implies an actual
channel outbox receipt.

The independent closure-only human fixture does not yet execute the
common Resident TurnProgram. Direct Reply/CloseTurn ordering and
composition are still open.

### Restart-interrupted active record recovery

Cold decoding already validates and normalizes persisted records.
The dialogue owner now closes each active record on the detached
History graph using the existing typed interrupt operation and
`resident process restart` reason. Accepted response bytes survive
unchanged; the existing cold record repair retains discarded drafts as
private diagnostics. Passive checkpoint modules are validated before
mutation. The closed prefix is promoted under the normal cut contract.
The owner admits a single `restart_recovery` save of the complete
repaired graph, waits for its exact physical receipt, and only then
reconciles archive membership bound to the new authenticated sequence.
Archive membership cannot be taken against the old active checkpoint.
The generated startup phase forbids Ready before both joins.
An unsuccessful or uncertain save faults startup without retry. A known
stale, not-applied save leaves the newer head untouched. Reopening an
already recovered record does not create
another repair checkpoint. No restored in-flight request is submitted.

### Common Resident ordinary text effects

`DialogueTextEffects` is an actual `EffectPort` for the common native
`Resident` TurnProgram. A composition transfers its already restored,
configured DialogueOwner and local text sink on the Resident FF/libuv
owner loop. The port consumes separate exact domain opening,
preparation, draft, acceptance, round-point and close receipts. It
does not run the whole dialogue inside Open or Generate. Journal and
model readiness are watched on that same loop; no Python effect
callback, nested turn loop, or blocking turn wait is needed.
The port keeps one active common lease, one monotonic effect identity,
one admitted operation and its actual domain credit. The common
TurnProgram and the generated DialoguePhase remain the only lifecycle
authorities; the adapter holds their immutable receipt values.

At a sealed tool round, before the next measurement, the active text
binding may lend the channel a synchronous publication capability.
The hub gathers bounded prefixes of plain user text from the global
mailbox in the same order as ordinary admission. Each input keeps its own
reply ID. Controls, interactions and rich bodies end that source's prefix.
Stop and finalization skip collection. Preview pins the exact membership
for budget admission. A later arrival waits for another round.

The owner appends one user item after the tool results. Source IDs,
text and the batch acceptance time stay with the conversation records
for archive projection. Only publication consumes the queued input.
Each request gets an acknowledgement. Only another source receives
the explanatory text. On the opening socket those
frames share the terminal write so they cannot collide with a preview.
A delivery failure cannot replay a published batch. The opening route
still owns the model response.

Reply consumes the actual pinned response after the round point and
hands only an owning text value to the local sink on the original
opening binding. The sink's outbox acceptance is independent of
durable checkpoint and physical transmission. Known refusal does not
revoke accepted History. Provider failure kind, submission extent,
HTTP status and storage facts are detached diagnostic values; DSO-owned
response and diagnostic frame pins cannot escape to the channel. Close receives the common program's explicit exit
intent and returns the separately observed memory and persistence
outcomes. Non-text effects are refused, not routed through a
compatibility path. An unsuccessful observation is never converted
into a successful completion or a retry.

The private direct Resident fixture composes the real model, History,
Prompt and FF journal owners with a local bounded-lifetime test
outbox. It verifies disk contents even before the local reply
admission. This does not yet make the existing independent human
socket/host use the common port, and is not admission of production
`run`. The actual channel composition, remaining domain surfaces and
complete production cutover gates remain open.

### Nonblocking local channel retirement

The physical ingress, outbox and framed listener owners now expose
separate close initiation and join observation. A peer that reaches EOF,
fails setup or finishes a refused delivery is moved into its original
bounded retiring slot; it cannot be reused until both physical
ingress/outbox close callbacks join and its fd is released. The listener
can continue serving other peers without reentering libuv. The close
wake callback is only a scheduling signal and cannot destroy the
notifying owner inline.

The human hub now withdraws publication before calling
`begin_close()`, returns a pending `LocalHubCloseReceipt` while the
listener/peer callbacks own work, and completes logical retirement
only in `poll_close()` after actual physical join. An unconsumed
accepted delivery remains a failed physical retirement, even if the
OS handles join; repeated observation preserves that failure.
The configuration transport uses the same physical split. The old
synchronous `close()` wrappers remain for detached standalone owners
only; they must not be used from the running shared Resident loop.
This removes the nested-loop requirement from peer retirement and is
the close contract required by the common local channel composition.

### Actual private common Resident human socket composition

The private candidate command `pal-native dialogue-resident-socket
--runtime-root ... [--deployment ...]` enters the actual common graph
through `pal_native_resident_bootstrap`. This independent static library
owns the common Resident composition and its stable effect port and
returns a typed startup/close/output outcome. The CLI provides only a
diagnostic sink. The separate `pal_native_dialogue_presentation` adapter
consumes typed receipts for both the ordinary comparison driver and
local channel; no duplicate model selection or owner rules live there.
The independent `native_resident_bootstrap_driver` links the same library
without the old CLI consumer. The actual HumanDialogueHost (real root
lease, identity, persisted model catalogue/settings and cold checkpoint)
starts on the common Resident owner; its cold receipt joiner has only
physical wake observation and exact ticket advancement, not the normal
turn loop or a separate human socket.
Only cold startup joins use the pre-existing initialization consumer.
The host transfers the unique native DialogueOwner and the same
selected-model/prompt recipe used by its ordinary text session under
an exact host loan. No independent ordinary turn driver survives
startup. The root lease remains held until the common domain and
the actual channel have joined.

`LocalResidentTextChannel` owns the original LocalHumanSocket,
provides its real ordinary text ingress via an owner-only
`HumanLoopIngress` capability, and binds the detached terminal text
to the original route's physical outbox. This capability does not
admit background or registered-body operations; slash text is
classified before any model request. The channel observes actual
closure receipts for unanswered routes, separately from local reply
acceptance/physical delivery. Explicit interrupt uses the actual
current chat lease; status uses the actual common view. Quit/signals
latch common resident shutdown, and the channel drains accepted
outboxes and asynchronous physical socket joins before the host
retires. Provider failures retain safe structured kind, submission
extent and HTTP status without crossing a DSO pin.

The native dialogue effects accept `OpenBackground` from an admitted
resident background turn. The sink resolves a single-use reference into
text and a reply binding. A missing reference or refused tool admission
releases that attempt without a synthetic close. Once opened, the same
dialogue owner handles checkpoint, generation, tools, reply and final
settlement. The opening has semantic kind `runtime_context_artifact`.
It carries neither a human author marker nor a channel target. Human
interjections remain exclusive to chat. A sink without an observation
source refuses the reference before any model request.

The same graph loan now also authorizes the retained human controller,
including its actual command registry and scope-bound one-use
confirmation tokens. Catalogue and think operations, model switch
advice, and compatible model selection run on the common owner loop.
The generated HumanResidentControlPhase separates target route,
advice receipt, confirmation and post-commit recipe rebinding. The
client receives the committed selection only from actual joined
receipts; a recipe rebind failure invalidates ordinary admission and
preserves the selection evidence. Shutdown joins the entire admitted
control transaction, not merely its first model receipt.

The private candidate now also admits explicit compact and portable
handoff with actual persisted identity. The retained Identity ReadLane
is started only after reservation of the control; the common loop
watches its exact fd/ticket, and only the joined, validated projection
may author the successor epoch. Identity changes never rewrite the
source L. The old recipe survives a healthy, uninstalled compact
failure; an installed epoch is rebound before ordinary admission.
A failed profile or compact candidate remains an explicit terminal
refusal. Shutdown joins the full identity/compact/selection/rebind
chain before physical retirement.

The same common socket supports an explicit absent model selection:
the actual catalogue generation is retained without fabricating a
request recipe, ordinary generation is refused, and a human-selected
model can be confirmed and bound later. Reset has a separate one-use
scope-bound request and domain ticket. It first validates the next
cold identity, commits and reconciles the actual reset checkpoint and
passive roster, and binds the new epoch before ordinary admission.
A durable reset with unresolved reconciliation is reported separately
from the physical close and remains a recovery obligation; no stale
recipe is reused.

Catalogue refresh now reads the trusted source with a constexpr FF
work blueprint. Only an immutable shared-mode read Lease crosses to
libuv's worker, which is retired before the physical receipt resumes.
The actual model owner validates and publishes the new generation;
the human controller and ordinary recipe fence advance only from its
joined receipt. An absent model remains absent across refresh. The
channel receives the terminal success only after the effect owner
applies that publication, and a failed/uncertain catalogue keeps a
known-ready old recipe or explicitly withdraws it.

The common socket now requests streaming only when the actual
selected endpoint admits it. Joined model text deltas are optional
previews on the exact local reply route; the channel records only an
accepted prefix. Rejected/backpressured previews stop without
blocking the model lane. The terminal sends only the verified
canonical suffix (or explicit prefix-mismatch error), never a second
full answer. Provider failure/interruption does not publish preview
text to History. Terminal and preview physical receipts remain
separate, including a terminal appended to an in-flight preview.
Status uses the actual owner model, effort, usage and activity
joined with the common admission/queue view.

The common socket also admits an explicitly authored `/btw` side
question in idle state or on an independent request route during ordinary
generation. It captures the existing read-only transient projection
on the actual DialogueOwner and consumes SideQuestionPhase's separate
model receipts on the same libuv loop. Side and main receipt FDs,
reply routes and accepted preview prefixes do not share authority;
the same terminal formatter verifies each canonical prefix. When
both are active, human interruption targets the ordinary turn, and
after ordinary settlement it targets the side question. A side question
never opens a main History record. Its tool messages use the side route. A different ordinary request or
mutable control waits until the side receipt has joined. Shutdown
stops admission, latches a side stop and waits for the actual side
terminal before domain and physical output retirement.

The local configuration socket is now mounted on the common Resident's
same libuv loop. It uses the actual retained configuration directory and
one exact work Lease through submission, lane wake and settlement.
Identity inspection/refresh and passive Memory inventory use their
native owner receipts; the closed cache patch uses the same native model
control receipt without changing the generation recipe. The human
session's exact prompt capture has exclusive use of the shared identity
read lane, but a later refresh during a held Compact model receipt may
publish a new identity projection without changing the already captured
candidate. Cache configuration refuses while a human operation is active.
The local adapter delays a new ordinary route while an accepted
configuration receipt is pending and drains both listeners and all their
physical output credits before returning the host/root loan.
Parser refusals also publish their actual physical admission credit.

For the non-mutating cold channel startup contract, use
`pal-native dialogue-configured-socket --runtime-root <private-directory>
[--deployment <manifest.json>]`. The same common Resident graph selects
all enabled, non-detached local socket declarations under its retained
root lease, before opening the dialogue/model/persistence owners. Each
exact binding must be a unique leaf path inside the canonical private
runtime root (not necessarily `pal.sock`). Empty inventory, any other
active provider, over 64 active sockets, an invalid or ambiguous roster,
or an incompatible binding refuse explicitly. Disabled and detached
other endpoints stay untouched and unmounted. Only selected socket
bindings are read; unrelated provider-private settings never enter the
common graph. The database remains read-only and startup/restart does
not run the recovery wizard, change endpoint fields or create a
replacement declaration.

One common local adapter group owns the exclusive HubDirectory lease and
stable per-endpoint physical listeners. It publishes readiness only
after every declared hub has mounted. The upper Resident text owner
consumes one normalized envelope and owns one exact ordinary route;
per-hub peer scope namespaces are disjoint, and the original request
IDs may repeat across channels. Immediate human controls and side
questions can use a different hub while an ordinary turn is in flight.
The route's endpoint and presentation target remain local. Shutdown
joins all listener/outbox lifetimes before returning this directory
loan, retaining unresolved physical/logical debt explicitly. No
dynamic provider is loaded by this candidate. The original
`dialogue-resident-socket` continues as the explicit single recovery
comparison path.

The independent `dialogue-socket` remains a diagnostic comparison path.
Missing production capabilities are explicitly refused, not silently
redirected to Python. This is not a production `run` selection.

### Offline embedding plan and status

`pal-native memory embedding status --runtime-root <directory> [--json]`
observes the existing public migration journal projection while holding the
same offline runtime lease as the legacy maintenance CLI. It does not
require a generation catalogue or open an embedding provider. With the
HTTP dependency available to the native build,
`pal-native memory embedding plan --patch-file <json-file> --runtime-root
<directory> [--json]` uses the native configuration identity owner for
both source and proposed settings. The patch is a strict, bounded JSON
object; URL validation uses libcurl's URL parser without any network
operation. Unknown, duplicate, null and malformed fields are refused;
malformed URL syntax, embedded credentials, non-HTTP(S) URLs and
unexpected patch/journal file types are refused. No configuration,
generation, migration journal or embedding is created or changed by either
command (the existing offline lease may establish its lock file).
The installed Python CLI hands these two human commands to the native
executable before loading Python memory business owners, and reports
launch failure without retrying through legacy. Migration execution and
resume are not implemented by these read-only commands.

The public `pal` CLI in an installation containing `pal-native`
uses the native entry for the implemented human configuration command
set (identity show/refresh, control status, memory providers/inspect and
embedding plan/status, core cache-reminder show/configure, llm list).
Argument syntax/defaults are shared with the portable CLI; no Python
domain owner is imported before the handoff. A selected executable
failure is reported rather than retried through another implementation.
The rest of the command graph has not been admitted by this handoff.

### Compact at a closed round

The published cut stays unchanged while the model is working. The
History owner computes a prospective cut through the last sealed
assistant or tool response. The active record must match the exact
turn ID and token, have no draft and contain no open tool batch.
Unsampled user input stays on the right. Capture, archive staging and
installation each verify the cut and active token. A changed record
invalidates the old stage even if the model returned the same summary.

If the right record contributed messages, the replacement keeps the
logical turn ID with a new revision and token. If all its messages were
unsampled it retains the original record. The archive covers the source
span. Execution retires its result references only after proving the
remaining suffix owns none. Reconciliation tracks the successor token.
The owner waits for the durable checkpoint and reconciliation before
resuming. Recovery closes an interrupted active successor before
reconciling the staged archive.

The human control registry identifies a bare `/compact`. During a turn
the channel keeps individual return routes until a common result arrives.
At the next tool boundary the resident checks that request before
interjections. A final reply or interrupt can instead leave the request
for idle processing. A healthy manual failure can continue through a
fresh preflight only when the budget did not require compaction.
A failed mandatory reduction or uncertain publication cannot take
that transition.

At a chat round fence the resident probes eligible channel messages and
tool observations without acknowledging them. It reserves their estimated
cost against the measured input and the current generation target. A manual
compact takes priority over the probe. When compaction is needed, queued
input and its snapshots stay with the channel until the new history is
durable. Preflight then probes again. Only an admitted prefix is published
to R, followed by a fresh budget check before generation. An observation
that opens a background turn already belongs to R and keeps its snapshot
when compaction replaces only the preceding closed history.

### Compact source, visibility and replay

The frozen span pins the original records for archive and retirement.
`history/frozen_compact_input.hpp` accounts for visibility exclusions
separately. A hidden message stays in the archive. Every other message
must occur in the source projection. The model host checks the projected
tool batches before either semantic or opaque submission. A result must
match a pending call by ID and name. An unresolved external replay
reference is an error. A snapshot retained by Execution has its own
custody proof and does not by itself require external replay material.

An image on a user message goes through the selected endpoint's ordinary
vision and replay checks. Do not strip images to pass admission. For
resident opaque compaction, a configured standard input ceiling applies
to the full source even when the caller has no pending input.

An idle manual request against a summary alone returns
`compact_unchanged` with `installed=false` and `not_submitted`.
This is derived from the captured history, including after restart.
It cannot satisfy a mandatory budget reduction. An empty history,
unavailable source or failed checkpoint must never use this receipt.

### Budget-driven native semantic Compact

The common TurnProgram consumes the actual native preflight budget
decision. A measured `compact_required` admission creates a typed
active compact ticket, not a generation or Python compatibility request.
The existing identity lane supplies fresh authors for the prospective
compact epoch. The compact request uses the closed source and old fixed
preamble; the new preamble is installed only with a validated candidate.
Only the unsampled suffix remains in R. After the new checkpoint and archive
join, the generated lifecycle returns to preflight for the same turn.
The kernel's bounded compact limit remains authoritative.

Both manual and budget compaction replace the active record at installation.
The successor can reuse its turn ID, but the sealed prefix, cache boundary
and per-turn snapshot captures belong to the old record. Drop those handles
only when the successor is installed. Execution owns any retained snapshot
references through the installed ledger. Rejected candidates leave the old
record and its captures intact.

Round checkpoints are best effort. A refused save emits a diagnostic and
the turn continues from the accepted in-memory history without replaying
tool effects. A local refusal leaves the durable cursor intact. Failed
physical writes invalidate it until verified again. A failed terminal save
still faults the resident.

A mandatory profile or candidate failure closes the active turn with the actual
failure and submission extent; no ordinary request is sent. An interrupt
while an already-submitted compact round joins prevents the ensuing
ordinary request, and the retained right record closes as interrupted.
An unhealthy durable transaction faults rather than concealing the
outstanding evidence. Independent diagnostic dialogue recipes do not
enable this effect automatically.

The selected opaque-window strategy uses the same active lifecycle.
The binding specifies whether the model needs the frozen tool definitions.
This authorizes no tool calls. The image owns the request shape, signed
or encrypted output validation, and usage normalization.
Its model-owned detached successor consists of prospective fixed
instructions and the exact unsampled suffix, which may be empty. The model program inserts
the new continuity item at their boundary and measures the resulting
successor before allowing installation. Only the prospective closed span is sent to
the provider compact operation. The joined successor count and archive
are prerequisites for resuming; a refused count does not install or
submit ordinary generation. The successor marker's existing conservative
token bound can include R. Ordinary common preflight now settles the
selected model's provider count plan when verification is necessary,
including tight post-compact budgets, without lowering that bound.

This entry describes the ordinary common resident, not production-wide
extension or execution admission.


### Ordinary preflight count settlement

The default common resident enables native budget verification for an
ordinary turn; the existing model owner selects local measurement,
provider probe, or required count using the bound catalogue policy.
A pending provider count retains the measured generation request and
the exact R projection. Native Prompt checks their pin and catalogue
identity before opening the bound count through the model Portal.
The generated DialoguePhase has explicit count open, observe, join and
settled transitions. The physical count is joined before using its
budget verdict (an immediate shape-owned count receipt is already
settled). A changed R is remeasured and a stopped turn cannot submit.
If an optional probe fails, the budget owner can return a conservative
admission alongside the failure. The resident validates its basis and
uses the normal generation or Compact decision. It emits a diagnostic-only
`count_probe_failed` record with the count failure kind, submission extent,
HTTP status, conservative estimate, target and Compact decision. No provider
payload is logged. Required counts, cancellation and failed joins cannot use
this path. The generation submission extent remains not-submitted during
the read-only count.

For model failures, inspect the resident's `pal-diag` journal lines. No
prompt logging is needed. `model_operation_failed` identifies the failing
operation, while `count_probe_failed` records a failed optional probe with
a usable conservative admission. `model_extent` belongs to the operation
named by `stage`. A submitted count does not imply a submitted generation.
Extent values are 0 (not submitted), 1 (unknown) and 2 (submitted).
The active turn token and zero-based round index correlate failures within
the process. When available, the budget fields describe the original
generation preflight, including whether the previous usage baseline matched.
Gemini count refusals identify the zero-based input step and its kind.

A successful count can avoid an unnecessary Compact or allow the
same R to resume after an opaque compact even when the conservative
local marker estimate counts R twice. If the original opaque
successor count is not a matching shape-cache digest, resumed
preflight performs its own exact count. Avoiding that additional
round-trip is an optimization, not permission to reuse weaker evidence.
The user-withdrawn active compact verdict has a separate typed
abandonment operation, rather than fabricating an invalid-request
failure for a cancellation.

### Archive calendar belongs to cold Identity configuration

The Identity ReadLane captures the persisted default user's archive
timezone once on its SQLite owner thread at initialization, independently
of the persona/prompt projection. A missing preference selects UTC;
an invalid named zone is resolved to UTC by the existing legacy
calendar policy and emits an explicit startup diagnostic. A failed
storage read refuses initialization. Fixture-only fixed identities
continue using UTC.

Manual Compact without an explicit zone, automatic budget Compact,
confirmed model handoff and Reset all consume that one selected zone.
The existing explicit manual Compact timezone argument remains an
override for that operation. A profile edit, refresh or Compact does
not replace the archive policy during the current process; an actual
restart reads the latest configured zone. This matches the legacy
ResidentHistory calendar lifetime while leaving the committed prompt
preamble and the archived UTC instants independently owned.

### Configured socket plus passive discard provider

The actual configured common resident additionally admits the built-in
`null` provider when an enabled, non-detached endpoint is explicitly
persisted with its canonical discard binding. It uses the same native
plugin preference and HubDirectory owners as the physical local
provider group. The ready record includes the full mounted
`channel_endpoints` roster and `passive_channel_endpoints`; a discard
endpoint is never allocated a human peer/request scope. A disabled
provider retains its configuration without being attached. Configured
startup and restore leave the persisted roster unchanged. An installed
first-party declaration can supply a default in-memory endpoint when
there is no persisted discard row. See the
[physical provider group](../channel/README.md#configured-physical-provider-group)
for the ownership and bounded verification contract.

### Owning normalized human body

The actual common Resident's ordinary socket path now sends a
`HumanBody` value through `HumanLoopIngress::offer` and the existing
FF Open effect. It no longer sends the inline legacy text member.
The opening program moves its owned input into the exact effect;
the effect and Dialogue/History owner move the semantic parts into L1.
There is no new shared pointer or serialized message JSON in this path.
The transport's exact opening reply binding remains outside the body;
the body types cannot represent provider metadata, assistant/tool
authority or a slash-control request. Existing socket wire framing and
the trusted Native human text command classification are unchanged.

The same native contract admits ordered text and already-normalized
inline image parts to the actual ordinary generation owner. It validates
the bounded value's UTF-8/data-URI framing (not file access or image
format detection); the model's bound Shape/Strategy still owns vision
support and request encoding. An artifact reference is a distinct
typed value but this composition refuses it before L1 publication
until the actual Artifact Exposure owner is connected. Raw attachment
paths are not accepted or silently discarded. The legacy inline and
registered-body Portal entry remains independent while transitional
Python-owner paths exist. No external language provider is implicitly
admitted by this change.

The generated TurnProgram and Dialogue relations are unchanged.
`check_human_body_opening.py` verifies the bounded human input source,
single owning transfer, publication and refusal properties on the
generated TurnProgramPhase. Actual rich-body tests exercise the real
Resident/History/Model/Shape/HTTP/restore path and the legacy semantic
oracle tests continue to use the independent Python checkout.

### Explicit physical adapter composition

The independently built common Resident exposes a unique owning
external physical factory parameter. The configured startup path
admits only explicitly registered kinds, composes their physical
slots with the existing socket and passive providers under one
HubDirectory, and uses the native human control and presentation
contracts for every active slot. It supports external-only operation
when such a human adapter is actually registered. The default CLI
supplies no external factory and therefore continues to refuse
unsupported configured providers. No Python interpreter or legacy
core owner is introduced into the independent executable. See the
[channel contract](../channel/README.md#explicit-type-erased-physical-adapter-contract)
for exact admission and delivery credit semantics. Full dynamic
language/provider composition is still a separate completion gate.

### Optional Portal language adapter composition

Build with `PAL_NATIVE_BUILD_CHANNEL_LANGUAGE_EDGE=ON` to obtain
`pal_native_python_human_queue` and, when tests are enabled,
`native_python_channel_driver`. The driver is an explicit private
fixture host, not a replacement public CLI. It initializes CPython
only in this optional executable and supplies the resulting typed
external factory to the real common Resident. No alternate domain
loop is created. The independent `pal-native` target remains
unlinked to libpython. See the [queued physical contract](../channel/README.md#queued-language-provider-edge).
The production provider registry/loading and life-cycle integration,
including language-package import dependencies, remain an open gate.

Configured external provider declaration admission now precedes opening
the domain graph. The cold host reuses the native plugin preference and
roster owner under the existing runtime/package lease, and binds the
exact selected provider/version to an explicitly supplied physical
factory. Disabled or removing claims remain unmounted; no manifest
entrypoint is executed. Existing native recovery/configured socket
paths and explicit injected fixture paths remain distinct. The optional
language host still requires actual provider registrations and cannot
grant unbound plugin service/port dependencies.

### Physical language image on the actual Native executable

With `PAL_NATIVE_BUILD_CHANNEL_LANGUAGE_EDGE=ON`, the NativeBootstrap
component additionally contains the fixed optional
`libpal_native_python_channel_image` image (platform module suffix).
The actual `pal-native` executable still has no libpython dependency.
The independent configured-human diagnostic entry can bind an explicit
operator-owned local registry:

```sh
pal-native dialogue-configured-socket --runtime-root <private-root> --language-adapters <registry.json>
```

The registry's schema is version 1, with exactly the interpreter path,
explicit import roots and physical provider registrations, for example:

```json
{
  "schema": 1,
  "python_executable": "/private/venv/bin/python",
  "search_paths": ["/private/installed-channel-adapters"],
  "providers": [
    {"provider": "local-provider", "version": "1.0.0", "module": "local_adapter", "kinds": ["local_channel"]}
  ]
}
```

It cannot specify an image path or an executable plugin manifest
entrypoint. The image is resolved relative to the same actual
Native bundle as the model host. Strict descriptor parsing, fixed
image identity and the versioned C entry precede any interpreter
effect. The Native configured endpoint and plugin roster still select
the exact enabled declared provider. The image is not even loaded
when no such physical slot is selected. CPython initializes on the
physical owner lane using the supplied compatible interpreter and
explicit search roots, independently of ambient PYTHONHOME/PYTHONPATH.

The image owns only the language port and interpreter; Native owns
the queued physical transport, ticket allocation, hub, Resident and
domain graph. Only after every physical slot joins and its transport
object has been destroyed may the factory finalize the interpreter
and retire the image. The exact close result is part of the Native
channel retirement receipt; unresolved physical/language cleanup
retains the image through failed-process exit rather than unloading
live code. This is the actual independent configured-human entry,
not admission of the still-incomplete public `run` graph.

### Human Memory Review opening

The common native dialogue mounts `/memory_review [batch_id]` as a
human control, not a model tool. The current physical route is resolved
by the channel owner and supplied to the existing review coordinator.
The FF work receipt owns an existing-only archive store on its worker
thread, checks the durable legacy-compatible owner, resumes the draft
transaction and uses the native review panel projection. Missing storage
is not provisioned by this control. A foreign owner or unconfirmed
storage transaction is refused.

For the private native socket, the same portable interaction wire
format carries the detached presentation, revision and button tokens.
A bounded native human control table retains the token-to-decision
binding for the exact physical scope and batch; action arguments do not
cross the wire. A selection with a wrong scope, stale revision, unknown
token or wrong input set cannot mutate the draft. Reopening replaces
the old binding; a retired or evicted card must be reopened. The
existing Review coordinator handles manual editing, accept/reject,
final human approval and empty-batch completion. With an exact bound
L3 provider, the same human submit/retry transaction invokes the
provider-owned batch operation through Portal and settles its durable
receipt. Without it, approval is durable but does not imply submission.
An unconfirmed receipt is not automatically resent; reopen reconciles
the matching durable batch receipt. Source dependencies require the
original producer verifier and cannot be guessed by the SQLite
provider.
A queued external physical adapter may explicitly opt into the
same detached interactive presentation. Its typed open-queue receipt
declares the capability; the legacy integer receipt means unsupported.
Only normalized authenticated interaction selections cross Portal,
not action arguments. Non-opted-in adapters receive read-only review
text with an explicit unsupported-interaction notice. The optional
language image ABI is 8. The common Resident, rather than the
Channel group, owns the image lifetime. All physical channels and any
in-flight FF review operation must join before interpreter retirement.

The optional descriptor schema 2 adds one explicit review registration
to the existing `providers` array (which may now be empty):

~~~json
{
  "schema": 2,
  "python_executable": "/absolute/path/to/venv/bin/python",
  "search_paths": ["/absolute/path/to/pal/src"],
  "providers": [],
  "review_provider": {
    "provider": "sqlite_vec_l3",
    "module": "pal.plugins.l3.native_review_facade"
  }
}
~~~

Native startup observes the committed SQLite generation with the actual
runtime-root lease and copies its own immutable embedding config into
the provider factory. The scoped plugin operation opens the existing
repository generation on the FF worker and reuses its ordinary atomic
mutation/receipt implementation. Receipt lookup is read-only and does
not provision storage; final approval is not inferred from a provider
receipt. The extension never constructs Python MemoryService or L2.
Production plugin composition, broader Memory service operations and
the producer-specific source verifier remain open.

The common owner retains the runtime/root lease until the exact FF
receipt, even if a shutdown interrupts the human reply. Such a shutdown
reports an unresolved control rather than a successful drain. The
private physical route and stored proposal data are not model input.

### Semantic Compact publishes candidate drafts outside the frozen history

The common human Resident enables the optional Pal continuity
`memory_candidates` contract for semantic Compact (explicit, automatic
budget maintenance and portable model handoff). The existing native
checkpoint validator normalizes those candidates and diagnostics. The
candidate digest binds the complete validated output, but the installed
summary contains only the continuity document and rendered context.
Proposal-free checkpoint identity remains unchanged. Provider-opaque
Compact is unchanged; it does not fabricate semantic candidates.

Only the exact installed, saved and archive-reconciled Compact receipt
can release a detached proposal. The human control/turn owner resolves
its existing authenticated physical route. An FF storage operation
observes the committed L3 provider and stages the original compact-run
identity in the existing archive Review catalogue, never creates a
missing archive, and never submits L3 data. Creation of the Review
table in the existing catalogue is part of this stage. The final
human card uses the same review coordinator and token binding as
`/memory_review`; all durable memory writes still require separate
human approval. The candidate, card, route and normalization facts
never enter the semantic summary or a model generation.

For automatic Compact, the ordinary Preflight continuation waits for
the first exact stage receipt. A failed stage does not undo the
already committed Compact; the live turn retains the original batch
and retries it once before its final reply or failed/interrupted
closure, using the same identity. The physical adapter appends the
detached card before the existing terminal frame; it does not create
a second completion or fabricate a successful receipt. Unconfirmed
publication reports an explicit warning. A successfully staged draft
can be reopened after restart even if presentation was interrupted.
The retained failed-stage draft is a live-turn obligation, not a new
durable outbox across a crash before first successful staging.

### Explicit human Memory index refresh

The native `memory refresh-indexes [provider] --limit N [--retry-failed]`
client uses the existing local configuration transport. No model tool or
slash command is added. The default is 32, the bound is 1–10000, and the
optional provider identity must be the exact admitted SQLite provider.
The schema-2 language descriptor can explicitly enable this separate
physical effect on its existing review registration:

~~~json
"review_provider": {
  "provider": "sqlite_vec_l3",
  "module": "pal.plugins.l3.native_review_facade",
  "index_refresh": true
}
~~~

Absent/false keeps the binding review-only; enabled requires the actual
`refresh_facet` Portal callable during cold composition. The current
private common Resident admits this operation only when idle and
no review effect is active. The existing configuration route pins the
owner, excludes new human work until the exact receipt, and sends one
owning operation to its existing FF storage worker. The provider opens
only the captured committed generation and uses its normal bounded
index refresh with the immutable embedding configuration. It does not
create MemoryService/L2 or select another provider. No locale-specific
channel metadata enters the request.

A provider refusal, unconfirmed physical effect, completed provider
result with failure details, and successful result remain distinct.
The operation object is retired on the worker before releasing the
receipt. Shutdown holds the root and language image until provider and
configuration work have joined. No automatic refresh retry. The
synchronous older private dialogue graph and unbound storage-only
graph refuse rather than route to a Python business owner.

### Offline embedding migration is an actual Native CLI owner

`pal memory embedding migrate --patch-file <file> [--batch-size N]`
and `pal memory embedding resume [--batch-size N]` on the selected
Native installation launch `pal-native` rather than its Python Memory
CLI. The thin launcher transfers the exact installed interpreter
spelling and package import root. Direct invocation spells them as
`--python-executable` and `--python-import-root`. The image path and
built-in SQLiteVec migration facet module are fixed by the Native
installation, not by a migration patch. No configuration metadata can
select another language implementation.

The executable owns the exclusive runtime-directory and package leases
before recovering a journal or observing a generation. It reuses the
same native migration coordinator and generated transition relation as
the existing binding. The physical language image (ABI 8) is loaded
only on the first actual provider request, not for a pure recovery of an
already published candidate. The scoped provider owns one candidate
SQLite/index/embedding facet. It cannot create absent candidate storage
or initialize Python MemoryService or L2. Both the live binding and the
optional physical image share the one typed Portal request/reply
converter.

The exact facet and interpreter are retired before releasing the
runtime lease. A cleanup refusal carries the existing durable migration
evidence and ends the offline process with the leases retained until
process exit. The public result projects only the original public
journal fields and preserves explicit failure/effect evidence. Neither
a failed language load nor a provider failure triggers a portable
retry. The general resident Memory owner and model/tool loop are
separate admission gates.

The physical language ABI 9 adds an optional committed-migration index
facet to the existing provider factory. Manual `memory refresh-indexes`
keeps the previous external contract. The independent `swap_work`
constexpr FF blueprint launches, advances one physical batch, interrupts
or joins a pause on a libuv work receipt. The durable runner owns exact
row/head/profile, including published precommit recovery through the
existing Jacquard phase relation; provider code owns only physical
identity and indexing effects. The actual language worker driver proves
this path without a Python Memory or turn owner. The common Resident
now mounts the actual `memory.swap-resume` human configuration route,
including the public CLI argument handoff. The generated background slot
retains one exact job and operation; successful launch returns running
status before its next FF physical batch. A cancelled job joins that
batch before pause, and shutdown joins before recording interruption and
retiring the provider image and root. Status and ordinary dialogue remain
live while the batch is held. Cold startup of the actual physical provider
joins a native catalogue recovery scan on its cold FF scope before
publishing readiness, then transfers the unique exact eligible job into
the same resident-affine background slot. No Python migration manager or
second runtime loop is constructed. Stale local reconciliation and any
known launch failure retain explicit durable receipts; paused/foreign
unpublished rows are not silently resumed or abandoned. General
prepublication migration and hot provider-generation registration remain
open; this is not a full release certificate.


### Memory maintenance and actual physical sleep notice

The common resident retains its exclusive maintenance lease while
the FF worker observes the durable last-user route and the actual
mounted physical transport produces a join receipt. The Jacquard
generation background relation distinguishes route inspection, notice
delivery and final work. Only a provider explicitly advertising
sleep-notice support in physical language ABI 15 can accept the fixed
maintenance presentation. The exact endpoint, kind, scope, correlation
and opaque target must match the provider's selected live route
snapshot; a persisted JSON object is never by itself delivery authority.
The same bounded queue and non-reused receipt ticket account for
physical completion separately from terminal ordinary replies.

Publication rechecks the identical external route after successful
physical receipt and before freeze. While the maintenance hold is
active, new human ingress remains buffered and does not rewrite the
selected route; independent human configuration receipts remain
available. Pause and Resident stop during notice join before releasing
the hold, with no new final operation after the closing latch.
An unavailable provider, unconfirmed or failed receipt, stale route,
or missing capability prevents freeze/publication. Automatic cold
prepublication recovery still requires absence of a persisted route;
a cold provider without its observed physical handle cannot deliver
from disk alone. Actual deployed provider registration is not asserted
by private fixture acceptance.

### Runtime-installed channel provider declarations

The configured channel selector recognizes both generic plugin channel
contributions and the existing runtime-installed provider manifest
directory. Native physical declarations explicitly bind endpoint types,
provider/version and adapter module; a conflicting claimant is refused
before loading the optional language image. Disabled providers do not
initialize the image. The installed package adapter uses the fixed
package-local native physical registration, never the legacy service
entrypoint. See the Channel README for the package contract and
remaining provider activation boundary.

### Installed physical language composition

The independent configured Resident can now build its actual physical
Channel and Memory facade registry from the selected runtime's installed
declarations, without maintaining a separate JSON registry:

```sh
pal-native dialogue-configured-socket --runtime-root <private-directory> \
  --installed-language-python <python-executable> \
  --installed-language-path <Pal-import-root>
```

The explicit interpreter/import roots describe only the optional
language image. The Native owner acquires the exact runtime and package
lease first, checks the endpoint migration marker, observes plugin
preferences and installed native facade declarations, validates
duplicate identity/dependencies and the committed Memory provider,
then transfers that same lease into the common host. The transfer
rechecks root/package inode identity. Configured channel selection
still verifies its actual endpoint/manifest contract under that lease.
No provider module is imported during declaration observation, and no
legacy ChannelRuntime or MemoryService is composed.

A native Memory contribution is declared in its installed plugin
manifest via `[native_memory]` (exact provider, module, index_refresh);
only enabled, non-removal-pending declarations with the implemented
Memory dependency contract participate. A committed generation without
its declared physical provider refuses before domain-owner startup.
Unselected providers do not initialize the language image. The
existing explicit `--language-adapters` registry stays available for
independent fixture/oracle compositions; it is mutually exclusive with
the installed declaration mode.

This is the common independent Resident composition, not a claim that
the complete public `run` graph is linked. Its production admission
remains a separate gate.

In installed declaration mode, explicit human `memory.attach` observes
current installed Memory declarations on the FF configuration worker,
under the existing configuration and exact root/package leases. The
owner joins the read outcome before publishing the declaration view or
requesting a physical mount. Mounted providers must remain exactly
represented. A provider, plugin or module already observed in this
interpreter cannot be relabelled or advanced to another version, even
after detachment; a distinct new contribution can be admitted. Existing
mounts can still be detached if their declaration was subsequently
removed. This is not online package installation or reload of existing
Python code: changed module lineage requires a separately retired image.
The explicit fixture registry mode retains its original fixed roster.

### Native human control presentation

The exact cold Native Control roster also supplies the physical provider
command menu. The same route snapshot validation used by `/control`
produces an owning name/description catalogue, excluding the private
confirmation and session-quit routes. Only mounted domain rows enter
it; aliases remain callable but are not duplicated as menu entries.
The catalogue crosses the physical mount Portal contract once, through
the language image ABI 22, as detached presentation data. A provider
has no control dispatch authority through this data. The installed
registry validates the bounded immutable tuple and does not substitute
or truncate a malformed catalogue. Telegram 0.3.13 publishes the
catalogue to its existing SDK command menu after successful pairing
and polling startup. Its existing provider-side diagnostic handles an
unconfirmed menu update (optional presentation, not failure of the
already authenticated input transport). No generic hot plugin control publication is claimed by this cold
command-menu projection.

The common Native resident also owns the interactive `/control` panel
for capable physical channels (physical language ABI 23). Its button
labels come from the same committed human declaration and exact
mounted route snapshot as command help. Each button binds an opaque
choice to a fixed typed Native Control command, never arbitrary text
or a callback. The panel and existing Model/Think menu share the
one-use generated PendingControl lifetime but have distinct menu
families and scope keys. Before dispatch, the owner checks the exact
human scope, family, revision, choice, current catalogue generation,
and mounted route. Successful selection retires the permit
before using the same human control dispatcher as slash input. The
Reset button opens the ordinary separately confirmed reset workflow.
Wrong/stale selections do not consume the current permit. Channels
without the negotiated panel capability retain the existing text help.
Browsing /control, /model and /think has no reading deadline. These
single-use cards still expire on replacement or session teardown. The
owner checks the five-minute model-switch deadline when the human
confirms, before starting any handoff work. An expired choice is
retired on use. Execution has no human waiting timer. Reset keeps
its separate 60-second domain permit. These routes are human-only.


The resident publishes a detached `ControlText` frame for the model
catalogue, thinking levels, model-switch advice and settlement, control
catalogue, prompt logging and activity/usage status. The only producer
is the existing native control presentation owner; model-generated
text always remains `TextDelta`. The owning frame includes the original
local socket diagnostic representation and the human text. The socket
converter preserves its existing JSON text (including the existing
confirmation suffix); physical language transport transfers only the
human projection and accounts for its actual extent. Human model
switch advice offers `/confirm` only for an admitted pending selection,
and distinguishes direct from compact-and-switch confirmation. The
physical provider never reparses the diagnostic or resolves control
commands. The usage projection distinguishes reported token totals from
unavailable usage. Status uses detached public model and context window
facts when available. It shows context occupancy only for a single
reported response. The separate `prompt_cache_policy` observation describes the last
opened resident generation for the active endpoint. Human cards show
Policy, Decision and Breakpoints, combining repeated labels in first-seen
order. The local diagnostic retains individual labels. The observation is
process-local and independent of billing, keep-alive and confirmed hits. The changed frame layout requires physical language
image ABI 16; the Python physical frame tuple contract is unchanged.

The installed declaration authority is now an explicit owning
`InstalledComposition` value, independent of whether it carries a lazy
physical language factory. The common Native host accepts an empty
factory only when the observed installed physical contribution registry
is empty and no committed Memory provider needs a binding. This uses the
same guarded root/package observation and lease transfer as the
language-backed startup. Enabled native physical declarations cannot
be silently ignored if their image is unavailable. The standalone
bootstrap driver exercises the actual configured Native graph without
supplying a language factory or mapping a Python image. This is
independent composition evidence, not admission of public `run`.

Model-switch advice carries the exact requested endpoint and thinking
level as detached display facts from the owning pending assessment.
The returned policy pin must match that target and its retained
catalogue generation/digest before any successful assessment is shown,
including a fixed-prompt fit refusal. A mismatch is an explicit control
failure; it cannot publish a pending confirmation. The native socket
advice and human physical presentation both identify the target, and
only an actual admitted permit offers `/confirm`. The display facts
are not a new setting, permit or provider-specific descriptor.

### Native human model-confirmation cards

A physical provider explicitly declaring `model_confirmation` may now
receive the native `model_switch_confirmation` card. This is distinct
from generic interactive / Memory-review capability. The native human
session allocates a random opaque card identity and choice token when
it publishes the existing pending selection. A typed `model_confirmation`
ingress carries no text, action arguments, model settings or model
messages. The same owning session checks both opaque values and the
original physical human scope before entering its existing `/confirm`
route and consuming the exact pending registry/domain permit. Stale,
foreign-scope, malformed and repeated selections cannot change the
scope, create a new permit or invalidate a different current draft.
Only the existing direct or compact confirmation transaction can run.

The detached projection has one button and the assessed target's
human-readable details. The provider maps its physical callback to that
opaque selection only after the actual UI publication receipt. Providers
that do not advertise the new capability continue to receive textual
advice and use `/confirm`. Local socket diagnostics remain unchanged.
The native language image ABI advances to 17 for the separate capability
and typed interaction value; existing Python queue open receipts and
Memory selection tuples remain accepted. Telegram 0.3.8 opts in,
retiring a previous model card in the same physical actor scope before
publishing the replacement. It never reconstructs a permit or reads the
legacy interaction store.

### Installed passive module selection

Actual installed declaration composition selects the passive Checklist
owner only from the enabled, non-removal-pending exact built-in
`checklist` manifest (module identity, supported version and dependency
contract). The core Memory and passive turn accounting owners remain
present. This owning module roster is transferred with the exact cold
root admission before any checkpoint owner is created; it is not
reconstructed from checkpoint data. Unsupported enabled Checklist
lineage refuses rather than creating a default phantom module. Explicit
diagnostic deployment rosters retain their own contract; when combined
with actual installed mode they must match the selected passive roster.

The existing cold manifest owner authenticates one of the known exact
predecessor descriptor sets and readable Memory schemas. A detached
conversion can add an empty Checklist or passive execution clock, or
remove only the exact schema-1 empty Checklist record. A nonempty or
malformed saved Checklist when the plugin is unselected is an explicit
restore refusal, preserving the original checkpoint. No history,
execution context or live state is inferred or discarded; the first
normal checkpoint commit publishes the new roster. Standalone legacy
comparison paths retain their established fixed passive roster. This
is the passive owner selection, not general plugin tool publication
or online plugin generation replacement.

### Cache notice lifetime

`cache_notice_phase.inc` is the sole transition specification for one
estimated cache notice generation. `cache_notice_lifetime.hpp` binds
the exact accepted timer IDs, opaque human scope/notice, cache deadline
key, actual physical presentation and withdrawal tickets. Retirement
does not erase accepted receipt obligations. A due timer must still
recheck the current observer before publication; physical completion
after retirement requires withdrawal instead of restoring action
authority. The terminal state alone is not a full join. An uncertain
withdrawal explicitly survives as a diagnostic. The separate actual
FF timer fixture exercises a late synthetic physical receipt after
cancellation. Verify the generated relation and the safety model via
`spec/check_cache_notice.py` (pinned Jacquard and TLC jar).
The installed estimated-reminder composition mounts this owner
only for the exact enabled Cache Reminder declaration. See below.

### Fixed physical cache notice contribution (physical image ABI 18)

The detached cache notice port is distinct from ordinary delivery,
Memory cards and model-switch confirmation. A Native show has only
an identity, three opaque choice tokens, context/remaining counts
and a closed fallback reason. The matching withdrawal has only the
identity. With negotiated `selection_ack`, the resident acknowledges
an admitted interaction by request and route token. For a matching
actor, card identity and choice, the channel now owns presentation
cleanup. The reminder retires as `ChannelOwned` without requesting
another withdrawal or claiming that a network edit succeeded. The
ordinary reply route stays live until the terminal delivery settles.
Expiry, invalidation without a click and legacy peers still use the
original observed route for withdrawal. The pending delivery owns the
receipt until settlement. Withdrawal failure remains visible without
keeping an unusable card route alive indefinitely.
The optional cache capability has its own negotiation and ingress
tag; older providers retain the prior open tuples. An unmounted
domain selection refuses explicitly, not as a Memory or model
control. Telegram 0.3.9 implements this fixed presentation.

The ordinary `/control` catalogue now traverses exactly the same
selected command declarations used to mount the native registry.
The absence of an optional cache or Memory command does not change
the identity/order checks for the remaining commands.

### Installed estimated cache-reminder owner

An enabled exact first-party Cache Reminder declaration selects the
native estimated policy owner. The local human adapter preserves
only the exact capable ordinary route after its saved turn, then
the owner reads the coherent Model settings/deadline receipt when
idle. The resident's existing FF timer registry allocates the two
actual identities. Due callbacks transfer receipts; the owner pump
re-observes the exact Model anchor before the fixed physical show.
Human activity invalidates the current generation, and old physical
receipts retain their withdrawal obligation until they join. The
local admission pump defers human work only while that short
read-only Model observation is outstanding; already buffered human
input has priority over a new read or show.

The three opaque human selections consume one exact scoped permit:
dismiss, typed durable disable, or the existing human manual Compact
transaction. The owner never submits a model request because a
reminder timer fired. A policy or enablement change invalidates/reassesses
the existing selected route; lead/minimum-only changes are rechecked
at the existing deadline; cold startup alone does not recreate a
prior notification. Shutdown stops admission and joins both timers,
Model observation and any physical withdrawal before detaching the
sink. The configuration presentation reports `timer_owner:
estimated_reminder` and live activation for the installed reminder
mode. Automatic economic keep-alive is deliberately not claimed as
mounted by this owner.

The companion paid deadline owner is separate from the human notice
lifetime. `cache_paid_deadline_owner.hpp` accepts only an immutable
typed Model deadline, schedules an exact resident timer port, and
passes only its key and expiry to the fixed heartbeat operation.
It owns the action even after a cancellation intent is acknowledged;
new deadline admission requires the old timer, active receipt and
any admitted cancellation receipt to have joined. Demand retires the
deadline before a due action can begin. Temporary busy admission is
retried only inside the original expiry. Missing completion evidence
marks the owner unclean and cannot grant renewal. The generated
CachePaidDeadlinePhase and the separate payload model are checked
with `spec/check_cache_paid_deadline.py`. The driver currently tests
the scheduler's typed ports; actual Resident composition must still
connect those ports to the Model lane before claiming live scheduling.

The common Resident now mounts that paid owner using the same FF
timer port as the notice owner. The exact saved ordinary turn ID is
required to open a paid deadline. The fixed action occupies the
already generated Dialogue control phase; the separate cancel-intent
watch consumes its own model receipt and never releases the action
reservation. Buffered human/configuration demand retires the paid
plan before that input is admitted, including while a heartbeat is
in flight. A confirmed Book renewal with matching account and
advancing expiry requests a new coherent Model observation. The
Model receipt includes its committed usage snapshot, so status can
present paid attempts separately from human request usage.

Keep-alive configuration now reports `activation: partial`,
`timer_owner: paid_heartbeat` on the actual selected Native graph.
Automatic hot Compact remains an unmounted Resident obligation; no
claim of full keep-alive equivalence.

A joined stopped heartbeat now also admits the exact failed-renewal
human reminder path. Its original paid expiry caps the still-current
estimated deadline, and the failure is never reinterpreted as an
automatic retry. The new observation must prove the same anchor and
an explicitly ineligible paid account, including at physical notice
delivery. The two fixed reasons are unconfirmed renewal and provider
reasoning removal. Automatic hot Compact remains unmounted.

Paid Hot Compact preparation is now a distinct read-only Model
receipt. The exact economic deadline authorizes only the semantic
measurement under the resident scope. Its identity is retained in the
measured seed and checked at the projection boundary; no Book claim
or physical submission occurs. The fixed bound semantic Model
generation now rechecks that deadline, claims the economic Book
only after reserving the exact host stream, and transfers the physical
carrier to the selected Shape's existing prefix proof. Its first
physical pull may consume that claim only while the exact anchor,
persisted policy and original expiry are still valid. Cancellation
or rejection before pull cannot submit; closing joins the actual
stream and retires the exact claim. Ordinary raw generation cannot
enter this route and no new carrier is captured from the Compact
response. Its composed Book/HostStream safety contract is checked
using `spec/check_paid_hot_compact_claim.py`. The actual Resident
scheduler and memory publication are still separate unmounted
obligations.

The fixed hot Compact Resident action and result receipt are now mounted.
The timer owner admits either an exact paid heartbeat or an exact paid
semantic Compact permit. A Compact owns its Identity read, model claim,
physical join, durable History installation and recipe publication before
an outcome is released. Buffered demand cancels the exact intent only at
admissible boundaries; a late cancellation does not erase a committed
checkpoint. An admitted detached result (and, when applicable, the actual
Memory review proposal) retains the original human route until its
physical receipt joins. The review binding is the Memory owner's issued
batch identity, not the Compact source identity. No model call is retried.

Keep-alive configuration on the selected Native graph now reports
`activation: live`, `timer_owner: paid_heartbeat_and_compact`. The
physical-language image ABI is 19 and providers explicitly declare
`cache_hot_result` in addition to the older reminder capability. An older
provider cannot admit paid hot Compact on its route. The ordinary
estimated-reminder and paid-heartbeat contracts are unchanged.

### Native human Reset confirmation presentation

The common Resident now joins the existing exact reset offer/profile/
checkpoint transaction from a physical human card. The card has separately
issued confirm and cancel tokens, both replaced on each presentation even
if the textual reset request is renewed. The current scope, pending kind,
request and exact token are checked before any control transition. Cancel
discards the human draft and joins the actual domain cleanup receipt before
presenting success. Confirm consumes the same pending permit as
`/reset confirm <request-id>`; it does not introduce another reset path.

The generated HumanResidentControlPhase adds Idle -> ResetCleanup for
explicit cancellation. HumanResetCardSafety models the exact revision,
scope, one-use selection, cancellation isolation and cleanup join. The
existing HumanResidentResetSafety also includes the cancel path.
Physical-language image ABI 20 declares the new reset capability; an older
provider returning its original shorter capability receipt remains a
text-only Reset route. The adapter does not interpret arbitrary commands
or model output as a card selection.

### Native model and thinking selection menus

The actual native model catalogue and effort reads now produce optional
one-use human menus. The authoritative pending control owns the exact
scope, catalogue generation, deadline and a closed variant of Model
target, target effort, current effort or return-to-models actions.
The adapter never supplies endpoint, effort, command name or action
arguments. A valid opaque choice consumes the existing generated generic
PendingControl before dispatching the corresponding native command path.
A menu is retired on intervening human demand, refresh, shutdown or
automatic hot Compact admission; invalid selections cannot replace or
consume a current menu. Menus use the actual steady-clock deadline.

HumanLine carries a single typed selection variant rather than separate
potentially simultaneous choice optionals. The physical-language image
ABI is 21 with an independent model_menu capability; older declarations
remain text-only. The actual model SO still decides supported effort
settings and switch/compact requirements. This is the native Model/Think
menu, not a general plugin control or execution interface.

### Attached task decisions

The optional task source on the owned facet can lend text, verified
attachments and public interaction projections. The resident routes a
task card selection only from human interaction ingress. A single FF job
borrows the event source. A selection received during an existing loan
waits for its final receipt, including any attachment continuations.
The libuv loop keeps servicing physical receipts during this wait.
The task and control reply routes are independent.

The plugin resolves the opaque choice against a bounded, mount-local
table. The Manager looks up the delivered request, compares the task
binding generation, endpoint, channel and control scope, and reconstructs
the action from the durable request. A missing decision receipt has
unknown extent. The resident never retries the action. The current
projection table does not survive process replacement. Rebind or recover
the outstanding workflow from its durable task state in that case.

Run the installed `notify_card` and `telegram_card` cases in
`tests/test_native_bunshin_public_tools.py` against a private release
prefix. They exercise a paused role, rebind replay, channel response,
durable Manager answer and card closure. The Telegram SDK is offline.
The TaskNoticeSafety model checks serialization, close and receipt
invariants. Task binding and action validity are runtime obligations.

### Memory proposals on task notifications

The producer borrows one ordered part named `memory_proposals`. Its stable
batch, candidate list and source record cross Portal as a typed proposal.
It cannot be submitted to a physical channel. The review port chooses
the configured provider and stages the batch through the same FF worker
and durable coordinator used by Compact. The task loan remains outstanding
until staging joins, the public card or completed diagnostic is delivered
and the part is acknowledged. Closing waits for already admitted work.

A detached notification ticket is distinct from the next incoming human
route. The resident binds the returned review actions to the authenticated
endpoint, channel and actor scope on successful presentation. Further
actions follow the normal durable review path. Producer verification runs
at submission. A stale source leaves the human decision recorded with no
provider write. The Telegram deployment tests use a private preloaded
Manager outbox, a real isolated executable, the offline SDK and an
independent legacy handler for the source hash and normalized content.

### Service attachments and LSP

Physical language ABI 50 passes first-party candidate IDs, versions,
mount permission and ordered plugin requirements to
`open_installed_tool_facet` alongside the separate Bunshin delivery owner.
Ordinary candidates must have matching module IDs, no outstanding
removal, no required ports and no channel or native memory role.
The adapter intersects those candidates with explicitly configured modules
of the form `pal.plugins_builtin.<id>.native_tools`. It reads the installed
package's `plugin.toml` before any provider import. Only that package can
declare the service registration and its optional delivery permissions.
Runtime TOML cannot select an import target or grant a service permission.
A mismatched service version refuses the whole attachment. Ordinary
`open_tool_facet` has no service authority.

```toml
[native_tools]
registration = "service.v1"
```

The plugin exports `register_service_native_tools(register, root,
set_approval_policy)`. A service cannot publish a task event source or
capture the reply route. Browser declares `publish_captures = true` to
publish snapshot receipts. An optional `isolated_transform` table pins one
indirect alias and canonical operation to a generation policy. Both the
adapter and execution host verify the binding before publishing the
registry. Execution copies the policy into the invocation before handing
it to the worker. The handler cannot replace that policy in a reply.

To mount LSP, enable its installed first-party plugin and include
`pal.plugins_builtin.lsp.native_tools` in the `modules` list in
`config/native_tool_providers.json`. This requires a matched executable
and language image. The resident attachment starts a separate LSP Manager.
All ten aliases use indirect discovery and invocation. Ordinary discovery
can borrow eight query aliases from an existing Manager. It cannot rescan,
prepare a workspace, launch or replace the Manager. An occupied endpoint
blocks ownership, including stale endpoint entries. Check the existing
Manager before recovering a stale entry.

The installed regression in `tests/test_native_lsp_tools.py` uses
`PAL_NATIVE_RELEASE_TEST_PREFIX`, a private root, a local socket and an
offline model peer. It verifies that the same Manager handles the turn
and that its endpoint disappears on shutdown.

### Browser service

An enabled first-party web_fetch 0.2.0 declaration plus
`pal.plugins_builtin.web_fetch.native_tools` in the provider list mounts
the existing browser service lazily. Only `read_browser_page` is direct.
The other 22 aliases use discovery. The browser profile follows the facet
lifetime across admitted turns. A role root and ordinary tool evaluation
cannot own this attachment. The plugin keeps the existing browser sidecar
protocol and dependency installation remains separate.

If `pal.plugins_builtin.artifact.native_tools` is also mounted, the facet
binds its stored-file import and delivery callbacks after both providers
register. Without that owner the screenshot reports a saved file with
registration unavailable. Aborting a registered screenshot retires its
artifact. Aborting a document result removes its unpublished captures.
Neither action repeats an interaction with the page.

To repeat the Linux browser test set `PAL_NATIVE_RELEASE_TEST_PREFIX` and
`PAL_TEST_BROWSER_ASSETS`. The latter names a staging directory with
`tooling/current` and `browsers` from the provisioned plugin. The test
copies these two directories into an empty root. It uses a loopback web
page, a loopback model fixture and a real Chromium process.

ABI 41 adds an optional capture list after the delivery receipt. Only
the mounted browser service can publish this list. Each entry carries
an ID, SHA-256, byte count and coverage. The resident supplies the
managed path and originating call. The original fourteen fields remain
unchanged for calls without captures. Upgrade the executable and the
language image together.

When a result commits, Dialogue keeps its references with the current
turn. Before checkpoint or compaction the Execution owner binds these
references to the current L1 table and turn token. A newer token can
append references. Replaying an identical binding is harmless. A stale
token, a reassigned ID or changed content fails before replacing the
owner. File retirement follows the committed history cut.

### Oversized tool results

The native output limiter publishes a full file through the Execution
snapshot writer before returning a truncated preview. The hint carries
an opaque ID for `read_result_snapshot`. Existing `nsnap-` IDs remain
readable. New files use the ledger's random 32-digit hexadecimal IDs.
The resident checks that the file is still regular and has the expected
size before committing any provider delivery. Abort attempts both file
cleanup and provider settlement. A failed write leaves an explicit
unavailability diagnostic and no reference.

### Skill writes through the resident tool facet

The installed first-party Skill 1.0.0 declaration and explicit
`pal.plugins_builtin.skill.native_tools` registration admit two additional indirect actions, `prepare_skill_candidate` and
`update_skill`. Ordinary
mounts keep four read/injection actions. A role cannot own the writable
attachment. No direct model tool is added.

The Skill plugin owns the schema, descriptor projection and JSON file.
An invocation stages its projected row privately. The resident commits
delivery after publishing the tool result. The plugin compares the
original descriptor under an immediate SQLite transaction before writing
the row and replacing the file. A refused commit lets Dialogue withdraw
the provisional result. Cancellation before commit discards the proposal.
The two storage systems have no shared crash transaction. Recovery from
process loss between file replacement and database commit still requires
reconciliation.

### Private Skill reviews

Skill and Bunshin share a wake socket. Each retains its own authenticated
event service, claim settlement and selection handling. Skill can send a
review even when Bunshin is detached. Its durable jobs live in the private
Skill database. Preparing a job returns a receipt after staging the immutable
input. Committing delivery permits dispatch. The optional
`workflows.background.v1` link gives Skill access to its own private direct
workflows. These use a dedicated workspace, role history, low reasoning when
available and a 16,384 token output budget subject to endpoint limits.

The reviewer submits a file and a compact report. Skill validates the result,
retains the diff, and routes review cards directly to the initiating channel.
The resident receives no workflow inbox entry. Existing installations must
include the Skill to Bunshin link in the host roster when both are enabled.
See [the Skill contract](../../docs/pal_skill_contract.md) for the user actions.

### Resident tool discovery

The ranked catalogue combines facet records with owning native declarations
before the host seals a generation. Native entries carry their own module,
namespace, family, rank terms and guidance. The host derives the input
contract from the same schema used for admission. The three direct controls
`search_tools`, `man_tool` and `call_tool` contribute catalogue records from
the frozen definitions. They retain one host dispatch path. Looking them
up does not make them indirect targets.

`observe_core` is indirect. Its callback reads the scheduler view, the
dialogue owner's joined checkpoint facts and the current plugin registry
on the resident loop. No history cursor, model prompt or message payload
is needed. The response names unavailable metrics in diagnostics. Missing
archive counts never imply an empty outbox. The saved sequence identifies
a confirmed checkpoint and can lag in-flight work.

Run `python -m tests.isolated_demo.developer.audit_resident_discovery`
against the pinned legacy checkout and a private installed release. This
compares advertised aliases and purposes, including deliberate renames.
Use the installed plugin management tests to check actual dispatch,
schema equality and detach/attach behavior.

### Installed plugin inspection

The installed human service exposes `list_plugins` and `inspect_plugin`
as indirect tools. The host lends a copy of the admitted manifest roster
under the active dialogue ticket. The service joins it with live plugin
management receipts, channel provider revisions, the cache owner and
exact Memory review mounts on the resident loop. This read does not
rescan the filesystem, import plugin code or modify preferences.

An attached tool plugin retains its own publication generation until its
membership is withdrawn. A different plugin can change the registry
revision without affecting that generation. Dependencies can suspend an
enabled plugin. A committed withdrawal can still owe cleanup. The named
view reports those facts separately and keeps raw callback diagnostics
out of the model response. An unconfirmed preference is returned as null.
The startup scan and package job records have different owners. Named
inspection reads just the selected installation record. Private config
keys remain unavailable. Native tool preparation runs on the resident
thread. It snapshots membership before passing owned work to the FF
facet lane. Only the completion goes back through the loop.

`inspect_package_status` enters the resident package service. The service
submits owned reads on the FF inventory lane and joins them on the loop.
An exact ID bypasses the newest-20 listing limit. A running job left
behind by a previous runtime is reported as interrupted without changing
the file. A malformed job fails the query. A bad installation record
appears in the errors list alongside readable records. Reads require
regular files no larger than 1 MiB and reject symlink traversal.
The reader projects running status only for the active job ID supplied by
the resident. A bounded wait applies only to an exact active job. Each
reader has a separate timer. Expiry submits a fresh read without starting
another operation. Completion releases the other readers. Cancelled timer
receipts still have to drain before releasing the runtime lease.

### Package operation receipts

`config/package_job_phase.inc` defines the per-job Jacquard authority.
The owner emits an initial write, then a launch only after that write
is durable. The caller's deadline can request a running handle. If the
worker finishes before that handle's write joins, the owner retains the
result and waits for the outstanding write. Worker completion never
opens a second write against the same predecessor. A scheduled notice
requires a committed terminal result. Its own receipt updates only the
notification fields. An unconfirmed publication carries an explicit
storage failure. The owner rejects stale IDs and revisions.

`package_runtime::Service` admits a single mutation. The executor
receives a typed launch and returns one completion on the loop. Its stop
callback requests cancellation and does not stand in for a worker join.
The optional notification callback returns acceptance or an explicit
failure. The standalone lifecycle driver supplies controlled backends.
The public mutation routes await real package executors and the resident
event source.

The worker-side prepare operation in `config/package_prepare.cpp` holds
the same package installation lock as the legacy installer. Only
`InstallBusy` is eligible for a scheduled retry before admission. A
hook returning EWOULDBLOCK has already run and must not be replayed.
Storage separates raw internal records from redacted inventory. An
absent plugin record permits builtin lookup. Invalid records, removal
markers and missing provider records fail before builtin lookup.

The distribution port takes the installed pal/plugins_builtin directory.
Runtime manifests cannot supply installation entrypoints. The bounded
TOML reader verifies package identity. Each hook runs only after its
stage is durable. Missing hooks produce explicit skipped receipts. The
hook process and cached artifact installer have separate typed ports.

`submit_prepare` transfers the host-selected interpreter, source root,
operation and stop token into one FF worker. The builtin hook port uses
a fresh process group and private workspace per stage. Python only
loads the installed plugin and runs the requested callback. A successful
exit still needs a valid result file. The worker holds the install lock
through process reaping and workspace cleanup. The resident loop owns
the receipt slot and can continue delivering timer events. Waiting for
a hook occupies one libuv worker until completion. Cancellation is
checked at most 25 ms apart during normal process observation.

The resident package service schedules a 100 ms retry only on typed
InstallBusy. A retry retains the original job, foreground deadline,
notification and status waiters. A per-submission ticket rejects stale
callbacks. Shutdown cancels the retry or requests worker cancellation
and drains all accepted receipts. The worker accepts host paths only,
never a source directory or interpreter from a tool argument.

Completion records bind the initiating turn and route outside semantic
IR. The observation contains a redacted, key-sorted terminal record and
a stable package message id. The source keeps the record until admitted.
A caller can peek at the stamp without acquiring the message. A claim
must match that stamp and transfers ownership once.

Only a successful exact-ID status query may attach a publication receipt.
The dialogue owner supplies the original scope after L1 publication.
Clipping, snapshot spill and rollback cannot consume the notification.
A receipt arriving before the final journal callback stays valid for that
job only. The service drops those early receipts when the producer joins.

CommonTextService binds the package queue to a separate BackgroundIngress
capability. The channel checks human demand and the owner view before
offering a record. The resident decides admission. A refused offer leaves
the record with its source. The observation opening redeems the exact job
and completion timestamp once. The channel retains the original UserRoute
until its terminal reply and uses the task outbox. A stale target cannot
redirect the reply to a newer session. Physical delivery and background
turn settlement have separate counters in the shutdown report.

Rebuild the resident and loop service consumers together after changing
the internal LoopService interface. The local hub driver supplies a
controlled source and admission receipts to exercise delivery on two
real socket sessions.

The installed management provider enables indirect `prepare_package`
when a host distribution is available. The command selects the first Pal
package on the configured Python search path during startup. A tool call
supplies only name, kind and wait_ms. The dialogue owner supplies the
original route for the exact active invocation. That route never becomes
a tool argument. A foreground wait expiring publishes a durable handle.
The same job continues on the worker, and a terminal notice can wake
the resident only while it accepts background work. Shutdown can settle
a retry timer before the service receives shutdown. The producer checks
the stop latch before accepting the notification.

Builtin preparation and the plugin fallback for a missing installation
record use the installed manifest and hook runner. The third-party
path validates the cache before delegating to the installer. A verified
artifact still returns an explicit installer-unavailable failure.
Reinstallation, install_package and uninstall_plugin remain open.

#### Package artifact admission

The package worker owns a snapshot of the checked bytes. The cache
reader binds the installed package id, kind and digest directory before
it traverses the tree using directory descriptors. The ZIP reader uses
libarchive with a thread-local UTF-8 locale. Both sources check the
manifest, SHA-256 inventory, runtime entrypoint and wheel metadata.
Checksums establish consistency with the manifest. They do not
authenticate the author or prove that an independently modified cache
came from the original archive.

The fresh archive path requires the caller to hold the install lock.
It compares an existing extraction against the supplied archive,
stages a private directory, syncs its contents and atomically publishes
or exchanges the directory. This path is exercised by the driver.
No hook runs during admission. Limits are 256 MiB expanded, 4096 tree
entries including implicit directories, 128 directory levels and
272 MiB for the input ZIP. The checks apply before publication.
Memory use can include the compressed input, the expanded bytes and
an existing cache snapshot during comparison. A future streaming
implementation should preserve the same checked byte ownership.

The resident must retain its runtime lease and the FF receipt slot until
all accepted work joins. Each write owns its record bytes, checks the
last published predecessor, stages a private file and synchronizes the
directory. The same FF submission code serves manifest observation and
job writes with separate typed completion slots. An occupied slot
rejects the next submit. The loop consumes the callback before delivery.

Use `spec/check_package_job.py` with the pinned Jacquard checkout,
TLC jar and a private output directory. The generated relation and
business model cover one attempt, one worker and at most one notice.
`native_package_job_test` exercises real file operations. The independent
legacy comparison uses deterministic operation stubs. Neither test
establishes resident activation or a working package installer.

### Plugin lifecycle boundary

The independent executable creates the tool facet and dispatch index
at bootstrap. The Portal description must include a positive generation,
an explicit discovery flag and a tool array. A malformed declaration
fails before readiness and the caller retires the opened attachment.
The dispatch table, catalogue and optional search index must carry the
same generation. The invocation carries that generation across Portal.
An unknown generation fails before any callback lookup.

`NativeToolExecutionHost::publish_routes` accepts an expected generation,
a detached candidate manifest and a retirement callback on the owner loop.
The caller must first stage physical callbacks under the candidate ID.
The host builds all indexes privately and checks the sorted direct tool
contracts, bindings and resident Memory ownership. Success preserves the
sealed provider tool batch and FF worker. Subsequent admissions see the
new routes immediately. A retirement callback can run inline or after the
last old physical job, delivery closure and isolated continuation leave.
The host pins the original operation and arguments during a transform.
End of turn or shutdown abandons any outstanding continuation. A refused
publication leaves the caller responsible for disposing of its candidate.

`submit_binding` sends a `ToolBindingChange` or `ToolBindingRelease` to
the facet's FF lane. Portal carries the original registration module,
base generation, unused candidate ID and requested membership change.
The callback adapter can withdraw a configured registration or create
a fresh instance after its previous registration has drained. The
implementation keeps resident service bindings outside this operation.
The task producer additionally returns a typed event binding. A release
only closes registrations absent from every other surviving table.
A cleanup error prevents reattachment. Root close retries the failed
cleanup. A direct route may become unavailable without removing the
definition from the model prompt. Its original signature and operation
are checked on return.

The `native_python_channel_driver --tool-bindings` exercise uses the
real Checklist registration and checks a fresh instance after withdrawal.
It stages, publishes and releases on one running execution host. An
installed candidate uses its packaged manifest to scope import refresh
to its facade and declared private implementation modules under its
own namespace. During registration, the importing thread reads source
even when timestamps and sizes match stale bytecode. Import failure
leaves the withdrawn route unavailable. A later attempt needs a fresh
generation ID. Unrelated modules retain their Python class identities.

Reopening an existing root keeps its session. Physical language ABI 47
carries a stable list of independently manageable installed providers and
a resident management declaration. To mount it, include
`pal.plugins.native_tools` in the explicit tool provider modules. It
projects the existing indirect `manage_plugin` contract. The native host
checks the installed roster and owns the management transaction.
Role roots cannot register this declaration. `manage_plugin` requires
exclusive execution within the batch. Resident drains preceding calls
before dispatching management, and the direct file-read window stops at
`call_tool`. This allows a model to request discovery, reload and inspection
in one batch. Later calls resolve against the resulting live registry, even
when reload failed. Plugin Hub still checks busy owners and outstanding
deliveries. The management declaration, Memory,
and registry inspection cannot be detached
through this path.

Physical language ABI 63 extends the Portal binding request for services
discovered after startup. Build the resident and language image together.
The optional payload carries a version, dependencies and a control flag.
The resident supplies a canonical first-party provider identity. Python
checks the installed package and explicit provider list before import.
A runtime manifest cannot choose an entry point. Existing cold bindings
keep their original admission and frozen direct tool definitions.

The management declaration enables the exclusive indirect `rescan_plugins`
route. FF reads manifests and preferences under the running host's lease.
The loop rechecks the host identity before publishing a catalogue. A
failed inventory read preserves the prior catalogue. A bad package
produces a partial scan. Healthy rows are published alongside scan errors.
Discovery adds detached registrations for eligible first-party tools.
It never reruns the startup dependency initializer or changes a live
mount. An existing registration retains its admitted service contract.
Disappearing files do not retire an owned registration.

Physical language ABI 92 carries admission and repair information across
the binding boundary. Build and install the resident and its physical
language image together.

A package can be present without an identity or a usable service. A broken
manifest appears as `Unknown Plugin` with a null `plugin_id`, a relative
location and a reason code. Use its exact `@plugins/community/...` name
from `list_plugins` for inspection. No name, entrypoint or permission is
inferred from the damaged file. A known plugin with a bad descriptor
retains its identity and reports a load error. Required dependents wait
for their providers. Independent plugins and the recovery socket remain
usable. The offline `check-plugin-roster` diagnostic still rejects an
incomplete inventory.

For a damaged Channel discovered at startup, repair the original
`provider.toml` and reload the exact `@channel/providers/<id>` location
shown by `list_plugins`. Discovery grants no authority. The installed
owner rechecks the package identity, configured endpoints, enablement
and existing grants. The Hub reserves detached endpoint identities before
starting the ordinary provider lifecycle. Composite tool routes publish
after physical registration. Use the provider ID for subsequent actions.
A later scan can report fresh disk damage without withdrawing the owner.

A previously granted community observer can be repaired in place. After
restoring the package, request `manage_plugin` with its listed name and
operation `reload`. The hub checks the current manifest, host grant,
dependencies and service contract before launching code. A disk scan
cannot retire an active owner. Check `disk_error` separately from
`available` when the running version still works. Independent observers
can stage a new process before withdrawing the old one. Exclusive devices
validate declarations before withdrawal and can still fail to start
afterward. Inspect the returned generation and cleanup result.

The host records a verified replacement group owner under
`config/.execution-owner`. A host policy may also specify
`execution_owner` for the initial installation. While the owner remains
granted, damage to its package keeps the group unavailable until repaired
or explicitly detached. The reservation grants no permission to run code.

Explicit `scan_and_attach_new_first_party` submits eligible new members
in dependency order through PluginBatchPhase and the existing attachment
owner. Each submission yields to the loop before starting. Even a
synchronous dependency refusal must return after the previous exclusive
attempt lease has expired. A failure appears in `attach_errors` and
independent members can still attach. Use `manage_plugin` to retry an
already discovered member. A late provider can add indirect tools only.
New resident roles, turn destination readers and direct tool signatures
require a cold composition. Community metadata discovery grants no
first-party import authority.

`ToolPluginAction` covers temporary attach, detach and reload. C++ drives
the existing management, retirement and attach Jacquard owners. A
preserved attachment keeps its instance. Reload publishes withdrawal,
waits for the last old receipt, then releases the old registration and
imports the replacement. The transaction reports committed withdrawal
even if cleanup or import fails. A rejected candidate is released and
its ID cannot be reused. Cleanup failure blocks reattachment until
reconciled.

For hard dependencies between managed tools, the roster supplies dependency
order. The installed manifest must agree with the declared requirements and
each upstream must be explicitly configured. The adapter checks this before
import. The native owner keeps persisted enablement separate from current
mount permission. Batch withdrawal retires attached dependents first.
If a dependent fails cleanup, its upstream stays mounted. The receipt
reports whether the requested root itself was withdrawn.

Attachment can mount enabled prerequisites. When restoring a suspended
dependent, the owner rechecks its immediate requirements. A second upstream
may have disappeared while the dependent was already down. In that case the
owner records the remaining blockers and waits for their attachment. A
disabled dependent stays down. This graph covers managed tool providers.
Channel, control and native memory roles have their own lifecycle owners.

Artifact can be withdrawn while Browser stays mounted. During staging,
the adapter binds screenshot import and delivery custody to the same
generation of the Artifact port. Withdrawal restores the unbound
screenshot handler, which reports missing storage. Old deliveries retain
their original callbacks until retirement. Publication leaves the browser
service and frozen model declarations intact.

The adapter skips imports for disabled and suspended providers. Packaged `native_direct.json` declarations reserve
the same frozen tool slots without creating handlers, catalogue entries,
services or sidecars. A disabled plugin with no packaged declarations
cannot be reactivated through this route. Regenerate direct schemas with
`python scripts/render_native_tool_surfaces.py` after a declaration
change and use `--check` in verification. Preserve object key order
throughout. Native publication compares the actual serialized contract
and canonical binding before admitting a new instance.

`disable` first retires the instance, then writes the first-party
preference. `enable` stages the activation, checks the service role
and removal conditions and attaches before committing the preference.
The FF lane runs the existing native plugin data owner against
`pal_runtime_settings`. A definite write rejection returns the current
attachment and preference separately. A failed enable write may leave
the instance attached and a failed disable write may leave it detached.
Before COMMIT, the storage owner checks that exactly one row changed
and verifies its key, value and timestamp. This catches an ignored write
and a trigger that silently changes the stored preference.

On an ambiguous COMMIT, the FF lane observes the key on a fresh read-only
connection. Missing rows and JSON null use the installed manifest default.
The original receipt remains an error with `preference_unknown=true`
even when the observed value matches the request. The lifecycle receipt
reports a committed logical withdrawal even if persistence fails.

If the read fails, the resident retains the exact pending Jacquard attempt
for that plugin. The next management request for that target only rechecks
the setting and returns `reconciliation_only=true`. No requested action
runs on this call. An unreadable setting keeps the attempt pending. A
successful observation releases the attempt and updates the effective
setting. A later explicit request can then change the plugin. Other
plugins remain independently manageable.

The ABI 49 task event binding resolves the descriptor and private
registration ID together from the requested tool generation. The ID
travels through Portal for take, settlement and card selection. Route
generations retaining the same provider share that binding. A new
registration at the same root gets another ID even if the OS reuses
its descriptor. The ID stays outside the prompt and delivery payload.
Only the resident may retire a source after its poll and loans drain.
The resident grants the event port only to the selected first-party
producer with its exact control dependency. Portal stages the source on
the FF lane. On the loop, the plugin transaction validates the proposed
dispatch and frozen tools before changing the poll. Only no-fail moves
remain between that change and route publication. A failed poll setup or
busy withdrawal discards the candidate and keeps the old routes.

An empty read allows withdrawal. A retained read keeps listening with
an open card or unconfirmed receipt. A stopped poll, retry timer, active
review, pending delivery or FF job also prevents withdrawal. Each
registration has its own turn reader, revoked on final release even
within one conversation. The old Manager closes on the FF lane after
the poll is withdrawn and its routes drain. libuv close callbacks own
only their handle storage and never access the next attachment.


### Installed channel code lifetime

The registered factory holds one ChannelGeneration per provider. The
first physical ticket identifies the code generation. Later tickets are
individual endpoint attempts. The physical language ABI 51 adapter calls
the installed package's Portal open and release operations. Standalone
queue modules retain their fixed open_queue contract and report unsupported
for package release. The resident checks the expected generation before
invoking release. On a busy or failed receipt the factory retains the
binding. Normal group shutdown releases code after all physical slots join
and before the language image retires.

The native_python_channel_driver --channel-generations check mounts two
endpoints, reconnects after editing a package, releases the old code,
mounts fresh code and rejects stale release in one interpreter. The
installed run test covers real dialogue, human control and clean shutdown.
The ABI 52 live provider path uses the same exclusive management call
and the same resident loop. Bootstrap grants the channel port only for
configured installed providers. An ambiguous tool/provider name refuses
startup. The default socket has no management entry. An eligible passive
endpoint receives one only from its admitted first-party declaration.
Its physical join is immediate because there is no listener or ingress.
The following asynchronous path handles external channel transports.
The loop acquires an ingress fence for every affected queue, observes
physical closure through the existing libuv wake and joins the exact
generation before remounting. It does not run a nested event loop.
The host keeps the management receipt outstanding until settlement.
Physical language startup and stop still use the existing bounded provider
thread waits. These waits can delay other callbacks on the resident loop.

PhysicalHubMount reuses the generated withdrawal, detach and reconnect
edges while retaining its directory pin. A new transport gets a fresh
scope prefix. The per-process prefix space is finite and exhaustion
refuses replacement before withdrawal. An unsuccessful multi-endpoint
mount joins its attempted registrations before reporting failure.
The installed management test covers provider-originated busy refusal,
sibling ingress recovery, same-version code edits, failed imports and
second-endpoint startup failure. The reload operation preserves the cold
command menu. Dynamic plugin controls require independent publication.

### Installed channel startup preferences

For configured external providers the cold selector reads
`plugin_bundles.enabled` in the endpoint inventory transaction. A disabled
provider keeps detached hub pins for eligible endpoints. No physical
registration is created and the endpoints are absent from the ready list.
The previous process's attached bit is never a live registration.
A disabled manifest or disabled endpoint still takes precedence.

Temporary detach and reload leave startup preferences alone. Disable
withdraws the group before writing. Enable uses the deferred commit path
in plugin management, so failed registration cannot publish an enabled
preference. This differs from the Python third-party path that staged a
durable write and tried to restore it on failure. Configuration writes
run on the existing worker lane, verify the row inside the transaction
and preserve private bundle configuration. A rejected write can leave
the live attachment different from the startup preference. Inspect both
receipt fields. Retrying enable on a live group only retries persistence.
An uncertain commit uses the existing observation and reconciliation
protocol. No preference write can grant management of the default socket.

### Human command publication on the resident graph

The holder of the current text graph ticket can publish a module through
`HumanDialogueHost::publish_text_commands`. Supply the owner, previous
mount (zero for a new module), callback generation, command declarations
and action declarations. An empty pair of declaration lists withdraws an
exact mount. The owner loop normalizes names and aliases. Optional built-in
names remain reserved even when the corresponding domain is absent.

`RouteRegistry::replace_batch` checks retained keys and prepares all new
mounts before a single registry publication. Slots are local to a mount
and route kind. A conflict in the last action leaves the preceding
commands, aliases and generation unchanged. The session retains detached
presentation data. The language facet retains callback payloads.

Human slash classification returns a canonical command, parsed arguments,
the original text and a native pin identifying owner, mount, binding
generation and parser slot. For panel requests the native one-use token
retains the same pin. An old card cannot select a replacement by name.
`resolve_text_action` checks the parser pin, target module and action
mount before returning the action slot and its declared access policy.
The caller still has to enforce maintenance, confirmation and lifecycle
access before invoking the callback. No control declaration enters the
model tool surface.

The installed language facet publishes callback slots only for modules
declaring `core:control`. Cold activation and replacement share the same
session registry. The task event publication barrier runs after candidate
validation and before the registry swap. An unrelated tool table rebuild
keeps the module's callback identity. The resident reserves the idle lane
through parsing and execution, then returns text on the original human
route. Parser and action submissions cross Portal separately. The Python
adapter holds callable objects and never receives the channel reply target.
Physical language ABI 54 adds per-mount interaction parser slots. The
panel binds both the command and its optional interaction parser to one
mount. Selection consumes the scoped card before submitting the parser.
Resolution rechecks the two slots, binding and action owner before execution.
The language adapter receives the selected interaction identity and key
without the choice token or routing information. Typed commands continue
to use the command slot. Generic dispatch keys and the built-in interaction
names remain reserved. Physical language ABI 55 adds the declaration confirmation policy.
It must match the installed facade and loader. The native registry derives
the requirement from the original command slot and also honors a parser's
per-action request. Both text and panel requests use the same gate.

The human ingress retains one detached payload and the exact command,
mount and binding pins. The existing Jacquard PendingControlPhase admits
a matching scope and identifier before the monotonic deadline. Retirement
precedes execution. Only successful consumption creates a move-only
ConfirmedPluginAction. The FF callback lane checks the mount, binding and
action again before submitting the saved payload. No pending approval
retains a callback, channel address or lease on plugin code. Expiration is
checked on use. Intervening input, rejection and shutdown clear the draft.
The bare model switch `/confirm` and reset confirmation keep their own
domain handlers.

Physical language ABI 53 adds live menu refresh. Rebuild the loader and
image together. Startup projects the catalogue after plugin publication.
On replacement the factory retains the snapshot for future starts and
submits it to each live installed provider generation. Providers may
register an asynchronous menu update callback. Each provider serializes
updates and coalesces pending snapshots. Enqueue success only acknowledges
local acceptance. It cannot certify that an external SDK applied a menu.
The installed socket fixture is in `tests/test_native_plugin_controls.py`.

### Updating a mounted service catalogue

Physical language ABI 56 allows an installed service to declare a
`FacetProjection` with a set of aliases and a callback that builds their
replacement. The rest of the service, its close callback, controls and
event producers remain mounted. The adapter derives the requesting service
from the calling alias in the pinned table. The optional field following
the invocation receipt carries that service ID. A capture tuple in this
position still belongs to delivery custody. A refresh cannot carry delivery
custody or captures.

The resident management port checks the calling generation and attachment,
allocates a new generation, then submits a binding change with attach and
refresh set and enabling clear. The physical callback only compiles the
candidate. Publication passes through the resident's existing route,
catalogue and frozen surface validation. A refusal releases the candidate
and reports a publication failure with the original effect extent.

Publication and retirement have separate receipts. An obsolete callback
table may still be held by another result in the same tool batch. Waiting
for all those results before returning the triggering result would prevent
the batch from completing. The resident releases the old view after its
last pin drains. A failed release records a cleanup error against the
provider and requires reconciliation. The service controls its own
connection identities across views. See the installed MCP cases in
`tests/test_native_mcp_tools.py`.

### Installed service deadlines (physical language ABI 57)

A published tool generation can declare a service deadline when a consumer
and its typed producer are both present. The resident owns one timer
identity through the same kernel deadline registry as cache reminders.
A binding change cancels the previous offer and requests an initial wake
for the new generation if needed. The callback takes a channel inventory
snapshot on the owner loop. It receives no user turn, message or approval.

The execution host submits the callback through its FF worker lane, pinning
the published generation through completion. Portal invokes the service
using the root, generation and copied routes. A positive delay schedules
the next wake in milliseconds, zero disarms and a negative receipt reports
a callback failure with a retry. A retired generation cannot re-arm.
Resident shutdown settles timers and drains accepted jobs before physical
retirement. The service defers while memory maintenance holds the barrier.
Existing per-turn destination defaults continue to exclude unbound routes.

A service can publish a typed deadline port under its own module name.
The adapter validates contracts and orders callbacks at candidate binding
time. A callback that writes to its supplier runs before the supplier
computes its next wake. Missing suppliers leave their consumers dormant.
Cycles or conflicting contracts reject the candidate. The old generation
retains its original callbacks and suppliers until retirement.

The resident takes ownership of SIGINT and SIGTERM before mounting
language providers. It keeps the libuv handles until child cleanup joins,
including rollback after a tool declaration is rejected.

### Schedule edits and route snapshots (physical language ABI 58)

The installed declaration names the exact aliases allowed to consume a
turn destination. This is independent of owning a Manager. Interactive
workflow capture still requires an admitted route with a control scope.
Active passive sinks and endpoints with no default can be selected by
scheduled edits, without gaining interactive authority. At turn end or
interrupt the facet drops the route. A provider declaring deadline writes
must own those aliases in the same registration. The host rechecks the
currently published deadline after the physical callback, even for an
uncertain write. It never retries the write itself.

### Isolated text requests

`DialogueOwner::isolated_text` accepts an owning instruction, user text,
scope and exact endpoint identity (catalogue generation, endpoint ID and
digest). The caller chooses measurement or generation. Both operations
reuse the generated SideQuestionPhase and the asynchronous ModelHost
ticket. Measurement ends after successful binding in Preparing. A
successful measurement returns `measured_input` with no stream, usage
charge or submission. Generation prepares the bound input again and
joins the physical stream before delivering a response. Text-only
length receipts retain their finish reason for the caller's batch
policy. A length receipt cannot authorize a tool operation.

TransientProjection builds a fresh system and user pair. No L1 selection,
tool definitions, interactive effort mutation, prompt logging, ordinary
turn cache capture or checkpoint belongs to this operation. A named
endpoint may differ from the interactive selection. The catalogue
identity and replay checks still apply. Tool transforms and human side
questions continue to require the selected endpoint.

This internal entry expects a trusted caller with a captured catalogue
binding. Plugin scope authorization and translating a bound plugin
request into this call belong at the service boundary. A plugin must not
supply its own digest as proof or access the resident implementation.

Use DialogueOwner::capture_text_endpoint on the owner lane before a run.
The read uses the existing asynchronous control operation without replacing
pending human switch or reset advice. ModelHost resolves either the active
endpoint or an exact named endpoint in its committed catalogue. Keep the
returned binding on the resident side and expose only public presentation
facts to the plugin. A stale generation or foreign owner cannot authorize
measurement or generation. An unavailable declaration fails the capture.

DialogueTextEffects exposes these operations to resident services on the
owner loop. Capture holds the catalogue reservation until the control
receipt settles, then releases it before calling the continuation. Measure
and generate use the private side watch. Neither publishes human previews
or accepts a human side-question interrupt. A queued operation owns its
callback through completion. During shutdown, quiesce joins the active
watch before detach. The callback consumes the native receipt on that loop.
Do not export a DialogueTurn, response pin or binding to a language facet.

TextRunResult is detached before invoking the client. TextMeasurement
reports ready=false only for an explicit local over-budget admission
during measurement. Catalogue, policy and provider errors retain their
own evidence. TextCompletion contains visible text, stop or length,
input and output usage and cost. TextFailure keeps submission extent,
primary and secondary diagnostics, cancellation and accounting evidence.
No provider response or reasoning block belongs to the plugin receipt.

### Isolated plugin text exchange (physical language ABI 59)

Build the language image together with the host. The added virtual
`create_text` consumes a registration token from an attached facet.
It does not start an interpreter or attach a provider. A port owns its
token and must be destroyed before retiring the image. The resident
takes a request, resolves a grant for the exact scope, purpose and
endpoint, then supplies its own captured catalogue binding. Only the
detached result is returned to the facet. A failed settlement is a
transport error, never a reason to replay generation.

The optional `native_text_portal_driver` exercises the Python loop,
socket notification, actual Portal calls, dialogue owner, HTTP completion
shape and the callback back into Python. Run the portal-text case in
test_native_dialogue.py with PAL_NATIVE_MODEL_BUILD and the installed
PAL_NATIVE_RELEASE_TEST_PREFIX. The separate isolated-text case still
uses the independent driver with Python disabled. The embedding fixture supplies
the run registration and owner grant. Production scheduling and the
generation pin for the installed service must be supplied by the resident.

`attach_text_exchange` transfers a unique language port to the loop.
A zero return accepts the join callback, including asynchronous watch
failure. Keep the image, generation and dialogue owner alive until the
callback. Each FF work item moves the port to a worker and back. The
owner loop alone dispatches model operations. A single Lease lineage
serves all continuations, including a refusal settled inside the read
completion. The duplicate read descriptor remains reserved until the
watch closes. The facet closes its writer after the last operation.
A failed exchange shuts down the socket and reports any outstanding
ticket. The frontend wakes with unknown submission extent if settlement
cannot be confirmed. Never retry generation from that signal.

`spec/check_dialogue.py --text-exchange-only` checks the generated
Jacquard relation and runs the two-request safety model with mutations
for grant bypass, stale settlement and unconfirmed release. Runtime
payload matching and transport behavior are covered by portal-text.

### Human failure display (physical language ABI 60)

Rebuild the executable and physical language image together. The
detached failure frame now carries optional human text alongside the
original diagnostic. Kernel-owned diagnostic codes are translated at
delivery time by the constexpr tables in `src/bootstrap/fault_text.hpp`
(every kernel enum is statically checked to stay covered) into plain
English that says what happened and what to do next; owner-authored
`human` text on an event takes precedence over the tables. Unknown
control events fall back to a generic sentence instead of raw JSON, and
events marked `diagnostic_only` are logged but not displayed. The
machine diagnostic is never shown as user text; `human_frames` writes
one `pal-diag {json}` line per failure, diagnostic-only or state-changing
control event to stderr so journald can retain it, while the protocol
keeps the diagnostic projection. `candidate_diagnostic` is bounded to
512 bytes of valid UTF-8 before publication. The socket keeps error_text
and optionally sends error_display for interactive clients. Piped CLI
stderr retains the diagnostic. Physical adapters receive the human text
when available.

The loader keeps the already loaded Python runtime mapped for thread
destructors even when rejecting an incompatible image before interpreter
startup. Adapter retirement still closes the image after its workers
join. No language image or Python runtime is loaded by this path when
no language provider is selected.

#### Preparing a third-party candidate

The package worker consumes the verified snapshot under the installation
lock. Its candidate contains the unmodified host payload and the proposed
environment. Check executes with the host interpreter. For a wheel,
the worker reserves a unique final path before check, builds the venv
in place, installs the private wheel and runs pip check. Prepare and
verify use the venv interpreter without resolving the bin/python link.
The hook runner receives the installed callback bytes from the snapshot
in a temporary workspace. Its context still names the package cache,
runtime root, destination and intended interpreter.

The worker writes each stage before its effect. Prepublication failure
removes only the candidate environment and records diagnostics after
redaction. A successful return means the record is running at publish.
The caller must keep the installation fence until the generation owner
has activated or rolled back and the final record is durable. The driver
currently stops at this boundary. Public third-party preparation remains
unavailable until the live switch and rollback path is bound.

Run scripts/native/spec/check_package_job.py with --jacquard,
--jar and --output, then repeat with --switch and a separate output.
The switch accepts exactly one receipt per job and outstanding effect.
Failure after rename reports AppliedError. Failed activation requires
owner cleanup before file reversal. A refused cleanup keeps the new
files in place. A failed final record keeps the activated generation
and reports an unconfirmed result. Neither outcome authorizes a retry.

The package file worker stages verified host bytes and the projected
receipt outside discovery under packages/previous/<kind>/<id>/<nonce>.
The caller retains the record, environment and install lock. Publish
exchanges an existing directory with that slot or inserts a new directory
without clobbering a concurrent creation. Revert checks the pinned
directory identities before reversing the operation. Only discard a
candidate still in the private slot. These checks assume cooperating
writers hold the installation lock throughout the switch.

package_publication::Flow coordinates a single job on the resident loop.
The caller keeps Flow alive through the completion callback. The FF slot
delivers an opened package, an effect receipt or a final outcome. Each
worker access ends before the next owner request. The generation port
returns the previous membership on withdrawal, an activation outcome
after scan and a cleanup or recovery receipt on failure. Release is keyed
by job and may follow a failed admission. A caller must only release a
gate held by that job. Use the publication path for both Install and
cached Prepare. Builtins return directly after their own durable write.

The installed prepare_package route now goes through package_publication
and package_activation. This supersedes the earlier prepublication-only
status. The generation gate borrows the existing management owner and its
channel port. FF observes the registry after publication and restoration.
Existing inactive members stay inactive. A requested attachment without
a registered runtime binding fails and reverses the publication. Discovery
cannot assign a community package the identity of an installed builtin.
Release the host only after pending replacement and recovery callbacks.

install_package and prepare_package use the same management-only indirect
action handler and job owner. A .palpkg supplies a verified cache for
future preparation. A legacy channel .whl instead supplies a private host
payload and .pal-provider-install.json alongside the common receipt.
Legacy provider repair requires the wheel again. The provider generation
owner must confirm attachment before reporting success for a live member.

For plugin removal rerun the package verifier with --removal and its own
output directory. Reserve the membership before writing intent. Undo may
run only before confirmed cleanup. If detach reports already committed
cleanup, retain a recoverable record. Retire precedes registry removal
and Finalize. An acknowledgement for a previous job is stale even if both
jobs address the same durable removal id.

uninstall_plugin runs through package_removal::Flow. The job ID identifies
one FF attempt. The removal record keeps a separate operation ID across
retries. Package activation reserves the member, requests detach and checks
the refreshed roster before forgetting membership. The worker retains the
install lock and directory handles through the final receipt. Ordinary
uninstall preserves settings and moves the generation under packages/previous.
Explicit purge checks declared paths against other owners before detach
and again before deletion. A pending purge survives retries. A failed
cleanup can have removed some files already. Consult the stage and pending
path in the package record before retrying. A new installation at the
same name invalidates a completed removal's authority to purge.

### Resident failure inspection

The dialogue effect owner emits one detached observation at settlement
for a failed turn or failed cleanup or persistence. The observation carries
typed codes, HTTP status and submission evidence. Provider diagnostics,
channel addresses, user text and DSO pins stay outside the failure owner.
Cancellation alone does not create a failure. An accepted history with a
degraded checkpoint and no primary or cleanup fault counts separately as
degraded. These counts describe observed settlements only.

The resident failure owner keeps the newest 32 reports in memory. The
indirect inspect_failure tool takes no arguments. It copies the last 16
reports on the owner loop and hands an owned window to FF for rendering
and file I/O. Snapshot publication uses the execution writer and the same
delivery and abort callbacks as ordinary spill files. File failure leaves
the summaries available with a partial diagnostic. An empty window creates
no file. This observation path does not perform repair, authorize retries
or infer service health. Reports do not survive a resident restart.

### Installed memory observation

inspect_memory_state uses the ordinary indirect execution route. The
resident reads the L1 table's total with an empty index range, observes
exact mounted provider tickets and detaches values for FF. No history
messages, mutable directory or provider objects cross to the worker.
The compatibility L2 count is zero. The provider list includes only
actual mounts, so the portable placeholder null_l3 is absent unless
mounted.

The worker checks the committed SQLite generation under the catalogue
read transaction and shared reader lock. It counts only active document
embeddings and skips maintenance journal and error samples. The access
estimate checks the provider write interface and embedding identity in
both databases. Empty unclaimed space is eligible only without existing
embedding rows or vectors. Observation never claims a profile. This
estimate cannot promise that a later write will succeed. The SQLite
facet creates providers per operation and has no retained embedding
error string. The empty last_error field carries no transport health
guarantee. Failed embedding counts still come from storage.

A busy generation reports a partial observation. A conflicting binding
cannot supply another provider's counts. No-provider observation opens
no storage. Other providers need their own inventory projection.

### Historical memory originals

The indirect read_memory_history route captures the mounted provider
identity, generation and a detached lexical adapter. FF runs the whole
read. Exact references take precedence over query and limit. Archive
search takes a pending revision snapshot, prepares tokens outside the
transaction, then checks the same rows in the final read transaction.
The revision owner checks the current generation and provider inside
each catalogue read. It applies tombstones to both archived and pending
results and refuses stale snapshots. These are historical records only.
This route does not install results into active memory.

C++ builds the ordered phrase windows, OR expression and BM25 lookup.
ASCII tokenization is local. The SQLite provider receives one batch of
non-ASCII lexical strings through Portal for dictionary-compatible
segmentation. No provider receives the whole document through this call.
A missing tokenizer or malformed receipt fails the search.

The tool returns the titled, canonical historical document with
original_index removed. Arbitrary-width integers are preserved as JSON
integer tokens. The optional structured IR field cannot represent
these values, so the document is carried once as tool content under
the ordinary output and snapshot policy. Errors retain a separate
structured receipt. The generic IR numeric contract is unchanged.

### Authorized memory batch retries

The indirect `commit_memory_candidates` action accepts an exact batch ID.
The model has no review route or decision input. The human control owns
approval. Both enter the same review coordinator on the FF storage worker
and retain the admitted provider and producer bindings until completion.
The coordinator checks for a durable provider receipt before a retry and
checks the digest before a fresh submission. The Hub supplies the unique
admitted workflow issuer. A task proposal must carry that issuer as
`source_kind`, a batch in its `<issuer>:<id>` namespace, both task and
workflow IDs and a dependencies object. The decoder checks the event
shape. The review owner checks the grant at staging and uses the live
proof port for that issuer on commit. Stored data cannot choose a module.
The bundled [role image](../plugins/workflow_image.hpp) fixes the
sandbox environment allowlist and the Python entry points at build time.

A completed batch returns counts, references and public receipts. Neither
the draft nor the raw provider payload is a tool result. A failed settlement
after provider submission returns unknown effect and reconcile_first.
The next call reads the durable receipt before considering a new write.

### Dreaming from Memory

Memory declares the indirect `manage_memory_dreaming` contract. The
resident validates the operation and arguments and looks up the current
service grant on each call. A missing grant leaves the declaration visible
and returns unavailable. The Python plugin supplies a dedicated action
factory. It receives no command text, slot, confirmation grant or human
route from the caller. Only a mounted shared action without a confirmation
requirement may accept this operation. Human /dreaming remains independent.

During an admitted tool invocation the dialogue owner can read the
selected endpoint through a separate ModelHost ticket. Only ToolBatch
may open this read, which never changes the active selection. Plugin
measurement and generation use the isolated side lane and the existing
scoped text grants. Tool guidance reads through the service port so the
text exchange can borrow the effects owner without acquiring a second
Lease root for the same object.

A manual run reports started after the generation worker accepts its
reservation. A tool preview reports started with its private directory
after FF admits the action. The service retains the binding until both
the action and text watcher join. The terminal event records success
or failure. Human previews still await the full report. A start receipt
alone never certifies successful publication.

### Installed plugin failure and shutdown under Memcheck

On Linux, use a private installed release prefix with test dependencies.
Run from the checkout with that prefix's interpreter. Use a fresh private
report directory for each invocation. The test creates separate temporary
runtime roots and a loopback provider.

```sh
export PAL_NATIVE_RELEASE_TEST_PREFIX="$prefix"
export PAL_NATIVE_FAILURE_MEMCHECK_DIR="$(mktemp -d)"
"$prefix/bin/python" -m pytest -q \
  tests/test_native_failure_observation.py::test_installed_failure_window_and_snapshot_delivery
```

Both cases exercise a mounted checklist plugin, model failures, subsequent
inspection and graceful shutdown. The full case fills the failure window.
The partial case makes snapshot storage unavailable and then restores it.
The setting affects only this pair of tests. Each directory contains the
resident log and a JSON report with actual mapped image hashes. If Pydantic
Core was mapped, the same interpreter runs an independent import and schema
probe, with a second log. The comparison reuses the stack matching rules
in the [benchmark guide](../live/README.md). Matching third-party losses
remain failures. No process is started against an existing Pal runtime.

### Resident diagnostics and L1 salvage

Only a **ready, confirmed SIGUSR1-capable** resident running the common
text service accepts SIGUSR1. Older releases and unrelated commands may
exit on this signal. Target the resident PID only, never its process group.
Verify the loaded build before sending anything.

On the owner loop the callback emits a redacted `resident_debug_scene`
via `pal-diag` and pins the currently visible L1, including drafts. A
libuv worker encodes the turns and seals the scene and history using
the existing runtime key and purpose `pal-resident-debug-v1`. Check for
`resident_debug_dump` with stage `published` before using the result.
Signals can coalesce. Busy requests are refused. A blocked owner loop
cannot service the signal. A failed write before rename leaves the prior
dump intact. Check the PID and capture time to exclude stale evidence.

The latest successful dump replaces `data/diagnostics/resident-l1.fernet`
atomically. Keep a private copy together with the matching runtime key
before another capture. To inspect an offline copy from the checkout:

```sh
PYTHONPATH=python .venv/bin/python scripts/native/persistence/read_resident_dump.py \
  --runtime-root "$COPY" --output "$PRIVATE/new-scene.json"
```

The new file contains **plaintext** and is created with mode 0600.
Keep it out of logs and delete it after inspection. This is forensic
evidence only. It can include unfinished protocol items and references
to separate snapshots. It does not contain external file bodies, plugin
state or unaccepted model output. Never install it as a checkpoint or
replay side effects from it. Capture does not advance the journal,
repair a fault, cancel a turn or call a model.
