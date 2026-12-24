# bunshin

Workflows hold a durable reference to their L3 generation. Roles, retries and
recovery borrow it read-only, including its embedding constructor. Writes within
the same generation remain visible; a swap retires that generation while existing
workflow and process references keep it alive. There are no workflow database
copies. Explicit forgetting uses the shared tombstone catalog. Memory candidates
continue through explicit review. Manager reconciles finished workflows and
interrupted registrations at startup and during its existing outbox lifecycle;
cleanup does not depend on Dreaming. Workflow creation runs in an owned worker
whose completion is joined through cancellation.

## Scheduled workspace paths

Resolve managed workspace identities under the current Manager root when
capturing a new execution. Older immutable revisions may still name the
pre-migration absolute path. Inside a proactive worker the host and Sidecar
data aliases and `~/.pal/data` point to the assigned worktree. Only a requested
frozen conversation archive is mounted, read-only. Resuming a blocked worker
does not refresh a previously captured source tree.

## Current role boundary

Each native role owns its model dialogue. The Manager issues a private role
root, enforces workflow and approval boundaries, and relays HTTP through
ModelFront. See Workflow ownership below for endpoint and lifecycle details.

## Historical worker and broker contracts

The following describes the earlier worker migration and its regression
fixtures. The v2/v3 broker is now test-only. Current checkpoint and Memory
checks are described separately at the end of this document.

A role using the explicitly selected Native Manager model profile binds
the passive Memory generation/provider observation before constructing
its runtime owners. The Native read transaction requires one live
workflow pin and a retained, published generation with an explicit
provider binding. The existing read-only repository and reader lease
remain the plugin facade; a second observation before publishing the
facade refuses a released or changed binding and closes the reader.
Provider queries for that generation reuse the admitted receipt rather
than reselecting a provider. A missing Native contract does not fall
back to the portable selector.

The selected role also binds its actual private Native L1 table, frozen
History root, metadata ledger, L3 directory, Recall policy, candidate
normalizer and (for pinned roles) versioned recall reference ledger before
runtime composition. The Memory snapshot port uses
the existing Native checkpoint codec without retiring role recall
references. The role's local History continues to use its own table,
not the common resident's table, and its pinned L3 repository remains
the read-only plugin facade. No execution or worker authorization is
owned by this data composition.

A role with a memory generation records the identities of recalled facts and
cases for its terminal `memory_refs`. Its checkpoint saves this mapping.
Older checkpoints recover the identities from saved L2 entries. Lookup at
delivery excludes forgotten references. Each role keeps its own ledger and
returns L3 tool results directly. The selected Native ledger accepts batches,
provides filtered source identities, and prepares a detached replacement for
checkpoint installation; the existing portable schema is unchanged.

Selected Native Manager-proxy roles bind the read-only Native Artifact metadata
repository to the same configured database file before constructing their
runtime. Record, representation, hot-state and scoped count reads use fixed
SQLite queries; the existing Artifact facade retains scope/TTL checks.
The repository has no write commands and does not open attachment paths.
A missing contract or invalid database schema refuses construction. This is
not a migration of attachment ingestion, protection or processing.

Selected Native Manager-proxy roles also cold-bind the exact read-only Model
data contract. One SQLite transaction observes the enabled endpoint catalogue
and its active/effort settings. The role uses detached validated immutable
endpoint specs, applies its existing per-role output budget override and
initializes its local settings snapshot from that receipt. An empty catalogue
is a real observation, not a trigger for a second read. Explicit later
catalogue refresh and unmemoized settings reads use the native read-only
owner. The selected role also owns its local settings in a separate FF
storage lane. Initialization uses the exact immutable capture; subsequent
reads, changes, nested transaction tickets and coherent refresh are
Native operations. No transaction writes the host database. The role's
existing LLM facade joins this owner at close. Effective effort resolution
uses the same Native declared-level policy as the Model host, with any
correction committed through the role-local settings transaction. The
role only evaluates its captured declaration; the host retains the actual
provider/image capability policy. The role-local usage aggregate also uses
the existing C++ Model ledger on the same FF lane; it keeps independent
process-lifetime counters, attempt deduplication and typed snapshots.
Settings transactions do not roll back independently observed usage.
Neither owner initiates model requests or reads credentials.

The selected role and Manager also bind an immutable Native catalogue view
to their exact captured endpoint DTO sequence. It owns exact-ID/vision
lookup, output-limit source selection and the common output budget rule
shared with the resident Model Host. The facade retains the original exact
integer declaration and checks the native index against its captured DTO.
Catalogue and role-cap projection candidates are prepared before
publication; an invalid or replay-affecting candidate does not replace the
prior view. An out-of-band facade snapshot assignment is refused, not
silently remounted.

The selected Manager also uses the existing read-only Native Model data
owner, from the configured runtime database path. Its model catalogue and
private settings are initialized from one detached coherent capture; the
local settings are joined with the Broker and never write resident settings.
The Manager observes the requested endpoint and, when required, the active
setting or historical alias inventory in one fresh read-only transaction.
The same existing assignment, identity, shape, fingerprint and budget
checks consume those typed values. The selected observation callback is
bound at construction, not selected after failed reads. Ordinary exact
lookups do not enumerate the unrelated catalogue. Portable requests retain
their original independent observer.

The selected Manager constructs its usage aggregate on its already-admitted
Native Model Host. The semantic Broker, model facade and Manager health
view receive that exact ledger, not a second portable usage aggregate.
The status facade retains a detached terminal snapshot only after the
Broker joins its operations and closes successfully; failed cleanup remains
retryable and does not publish terminal evidence. Legacy accounting remains
an independent portable profile.

The selected Manager binds a versioned Native replay receipt ledger on its
event-loop owner thread. It owns proof membership and capacity, one-time
trusted restart seeds, request identity reservation and exact join/retirement.
Live request receipts pin their scope even when the desired scope roster
changes. The selected proof codec streams the exact canonical JSON byte representation
of the relevant message/replay fields into Native SHA-256, without producing
a full JSON string or materializing owner metadata. It preserves the
portable digest, including exact wide integers and compact proof prefixes.
The transport facade retains only its physical stream controls. Neither
a rejected seed nor a capacity refusal publishes a partial receipt; a
receipt failure after physical submission preserves that submission fact.
The independent portable reference is explicitly constructed in tests,
never a fallback after Native refusal.

Effective local effort resolution and ordered inventory snapshots now
execute on the same selected Role/Manager Native FF settings lane, with
the existing exact transaction ticket. The lane reads/normalizes the
private setting, invokes the shared model effort resolver and applies
only its accepted default repair. A declaration refusal stops the
ordered batch; prior successful repairs retain their existing semantics.
The facade supplies model declarations and materializes receipts, not
separate get/resolve/set transactions. Host database settings stay
read-only, and usage accounting remains independent of settings rollback.

Role and Manager catalogue snapshots and Manager assignment-specific
model configuration use the same cold-bound Native output override
projection. It selects the requested value or the context-window ceiling,
not the ordinary generation-budget ceiling. Canonical hexadecimal
magnitudes cross the Portal and the receipt selects the original exact
integer; there is no uint64 truncation or new Python budget policy.
The independent portable rule remains available for the legacy profile.

The selected semantic client and Manager admission use a Native model
identity codec for the full detached endpoint fingerprint. The selected
Manager also derives its existing assignment scope and replay-ledger
retirement keys through the same bound policy. The common streaming
JSON digest primitive preserves the two historical encodings: sorted
UTF-8 endpoint JSON (including the legacy nonfinite float spelling) and
compact ASCII JSON for the run/attempt scope. The old digests remain
independent portable oracles; no provider access, replay authorization
or model selection is added by this codec.

The route-origin value codec is shared with the Native Model Host's
cold endpoint catalogue, selected endpoint descriptors and Manager's
historical alias verification. Selected role metadata binds that same
codec without opening any provider transport. The native receipt
preserves the legacy ASCII JSON origin bytes; role and Manager no
longer compute a separate Python digest for their selected model
runtime route facts.

The selected Manager cold-binds a Native endpoint assignment policy
instead of calling the portable endpoint admission function. The existing
read-only transaction supplies the exact configured endpoint, current
active setting or alternate historical alias roster as needed. Native
selection preserves current-ID precedence (including disabled endpoints),
verifies the historic origin digest and rejects ambiguous aliases, stale
active selection and unavailable endpoints. A second typed receipt
checks the projected configuration's shape and fingerprint. The facade
marshals detached facts and maps existing public errors; it neither
grants provider access nor retries after refusal.

The selected Manager also binds the semantic request envelope/options
policy to Native. The native receipts check the exact authenticated
run/attempt identity, request operation and option combinations, model
identity, output ceiling, successor eligibility and finite timeout. The
canonical DTO facade supplies exact Unicode identities and arbitrary-width
positive integer magnitudes; it does not parse provider wire or infer
authorization. Auxiliary capability facts come from the already loaded
model image's read-only binding policy, with no provider submission.
The independent portable request policy remains the legacy oracle.

The selected Manager binds the versioned semantic metadata projection at
cold composition and uses the same policy at authenticated assignment binding
and request preparation. Its C++ field declaration is specific to the
cross-process Role/Manager RPC, not a local resident IR compatibility gate.
Portal carries field names and returns retained indices plus owner-authored
scope/endpoint overrides; opaque values remain in the facade. Existing
request vocabulary, message field removal, replay/cache ownership and
endpoint fallback prohibition are unchanged. The portable projection is
an independent legacy oracle and never a selected native fallback.

The selected Manager also binds its restart replay source to the Native
checkpoint observer before bootstrap. It uses the same managed attempt
directory convention as checkpoint publication. The observer opens only
the fixed continuation-input record, without symlink traversal, verifies
its exact selected digest and logical role identity, and authenticates it
with the existing read-only checkpoint codec. It projects only inline L1
out of the authenticated private record, preserving exact raw numeric
values for the existing message converter. No coroutine state or unrelated
snapshot module crosses the Portal receipt. The existing synchronous
checkpoint observation scheduling and portable oracle are unchanged.

The selected role's semantic generation stream also binds a versioned Native
receipt guard before constructing its LLM facade. The guard owns only stream
admission, retry/physical-attempt identity, update sequence, terminal and
joined-receipt facts. The existing Sidecar framing, submission control and
semantic IR/usage conversion remain at their current boundaries. The guard
never initiates a request, calls a tool or gains provider credentials. An
explicit portable role uses its independent data guard, not a fallback after
a Native refusal.

The auxiliary semantic operations (preflight, count, compact, compact
transaction) use their own versioned Native single-receipt guard on the
selected role. It admits only the expected operation, checks model/replay
identity and the actual receipt fields, and joins exactly one receipt
following any provider admission. Replay window semantics remain with
the existing typed model window validator, not the envelope guard.

## Workflow ownership

Workflow progress is reconstructed from the Task binding, workflow aggregates,
persisted graph generation, nodes and role receipts. The effect dispatcher
leases and acknowledges durable work. Node acceptance and recovery enter the
same graph scheduler. Workflow finalization packages the commit recorded for the
accepted sink with its bound verification reference and queues delivery to Pal.
Memory candidates follow the existing review path.

For the independent Native resident, the human Review coordinator owns
authorization and settlement. Only after that authorization and receipt
reconciliation may it ask the originally bound Bunshin producer for a
point-in-time source observation using `validate_memory_proposal_source_v1`.
This local Manager RPC accepts the stored source JSON as an opaque string
and returns a versioned typed receipt from the cold-bound Native read
owner. It does not start or discover a Manager, mutate a workflow, or
authorize a review by itself. Refused, absent, or older producer versions
cannot fall back to the portable predicate. The explicit portable Manager
retains its existing boolean RPC for legacy consumers.

New Verifier assignments using `module_verification.v2` submit a verdict and
batch findings with counterexamples. Execution findings can cite a tool call ID.
Software PASS requires a successful run of the complete verifier suite on the
current candidate and corpus. At the sink the Verifier exercises the delivered
entrypoint across the system scenarios and cites the successful calls. A suite
that drives the public entrypoint can supply that evidence in one run. A failed
LSP diagnostic can be explained in the PASS note. Pinned v1 profiles and retries
retain their checklist and YAML report contract.

The explicit stopped-runtime cutover upgrades schema 29 or 30 to 31 in place and
preserves the database and checkpoint files. Ordinary repository opens require
the cutover first. Manager startup and cutover hold the same runtime ownership
lock. Keep pre-lock Managers stopped throughout the upgrade and drain live workers,
including old stdin-based questions, before replacing the host.
For older databases, archive cutover records the staged installation before
moving the old runtime. Rerunning setup after interruption resumes that operation.

The Manager web broker constructs only Execution, Web Search and Web Fetch.
Its shared runtime has no workflow or memory dependency. Runtime constructors
register resource cleanup before publishing modules and transfer ownership only
when construction succeeds. Shutdown closes web-request admission first, drains
already-admitted requests under the shared lifecycle gate, then closes the runtime.
Concurrent requests remain independent. Manager and web-runtime close operations
retain and join their cleanup tasks through repeated caller cancellation.
Cleanup retains unsuccessful actions for retry and never replays an already
successful resource closer. Role runtime cleanup uses the same owner and drains
execution calls before releasing its resources.

Package layout:
- `pal.bunshin` is the single implementation and public package; it has no
  parallel versioned implementation or compatibility import package
- `capabilities.py` owns Manager/plugin integration; `workflow_capabilities.py`
  owns public Task, Workflow, and catalog operations
- `catalog.py` owns editable profile/family overrides; `workflow_catalog.py`
  publishes immutable Family bindings for workflows
- `architecture_compilation.py` compiles the resources in
  `architecture_templates/` and `architecture_specializations/`
- `storage/` owns transactions and `semantic_orchestration/` coordinates attempts
- `native_role_attempt.py` runs the role through the standalone resident
- formal models live in `spec/bunshin/`

`start_bunshin_workflow.role_endpoints` optionally chooses an enabled LLM
endpoint for each bound role (`architect`, `reviewer`, `implementation`,
`verifier`) in planned or direct mode. These choices override the role's
Profile default in the workflow's immutable FamilyBindingArtifact, without
editing the catalog or resident model. Unspecified roles keep their Profile
default (or inherit the active resident endpoint if no default is set).
Skipped/external roles cannot have endpoint overrides. Replan, role recovery
and execution replacement consume the existing binding. Start and workflow
status report bound roles' pinned endpoints; null denotes resident inheritance.
Fresh planning from a cancelled, unapproved plan reuses its explicit endpoint
choices unless the caller supplies a new map (an empty map clears them).

Native roles receive the same rendered task text as the original Bunshin
task envelope. The plugin projects the assignment, acceptance criteria,
workspace and immutable reference paths. A role can use the supplied
read_file arguments to read its task ledger within the existing sandbox.

Each attempt reads its endpoint and budget when issuing the role root.
ModelFront holds the upstream credentials and routes the admitted HTTP
exchange. The native child owns codecs, model dialogue and usage. The Manager
has no second LLMRuntime or proxy usage aggregate. Endpoint refresh reports
`runtime_loaded=false` and `refreshed=false`. New attempts read the current
binding and an in-flight attempt keeps its existing endpoint.

Health reports `llm_model_service=native_role_v1`. The historical
`--native-model-service` flag requires native checkpoint authentication
and Memory source checks, reported separately as `native_memory_checks`.
A client requiring this profile checks both fields at startup and reuse.
The old Manager model broker, semantic admission and replay adapters live
only in `tests/legacy_host/role/`. The historical test transport uses
them to exercise the previous wire contract. The installed Manager uses
`role_root`, `role_model_front` and `native_role_attempt`.
Old v2/v3 model streams receive one unsupported terminal with
`provider_started=false`. Retired usage receipts are refused after authorization.

`RunLedger` projects live progress for the frontend. A role session can reuse
its run ID across retries. Registration binds the current assignment and attempt.
A terminal event puts a live worker in `exiting` until its owner confirms
cleanup. The durable SQLite records support recovery across Manager restarts.
Recording a submission writes its artifact receipt and the attempt's submitted
state together. Applying the business action settles that exact assignment and
payload hash in the transaction that writes the aggregate, events and outbox.
A replay checks the same receipt against the same aggregate and outcome. A
recorded `ROLE_FAILED` is replayed through failure settlement without entering
the role wrapper, and cannot discharge a successful business action. Exact recorded
results are replayed before worker preparation, using the original prompt
binding rather than the current source or a new clone. The settlement wrapper
may still validate the execution workspace needed to publish its evidence.
Standalone reviews pin one isolated checkout and its scratch directory. Their
published evidence names that checkout's bound target, not the source
repository's latest HEAD, and collects files from the actual prompt workspace.

Sandboxed workers mount `llm/models`, `llm/providers`, and `llm/endpoints`
read-only so the shared LLM runtime loads the same hook configuration as Pal.
The worker uses the harness's resolved Python executable. Its executable,
versioned standard library and actual loaded `libpython` file are mounted
read-only, including relocated Linux installations. Shared-library discovery
uses the host process mappings rather than build-time `LIBDIR`; it does not
expose the rest of the interpreter prefix.

`start_workflow.execution_mode` defaults to `planned`. For software-engineering
`new_requirement` workflows, `direct` binds the complete task to one repository
Coder/Verifier pair and skips Architect, Architecture Reviewer, and architecture
approval. The Manager supplies a single-node graph solely as execution metadata;
no role authors an execution plan. Both roles receive the same immutable task
ledger and work view. See [direct mode](../../../docs/bunshin_direct_mode.md) for
inputs, reports, clarification, recovery, and activation.

Pal workers enqueue events into a bounded FIFO. One sender
task owns nonblocking JSON-line writes to stdout; model and tool execution do
not await progress delivery. A full queue applies asynchronous backpressure.
Approvals, clarifications, terminal events, and worker errors await pipe-write
confirmation (not a Manager persistence acknowledgement). Shutdown flushes
the queue with a bounded deadline and reaps the sender. Interrupted partial
frames cannot be followed by another frame on the same pipe; required delivery
failures fail the worker, and an unavailable stdout falls back to reporting the
original required message on stderr. Manager recovers structured failure and
retry metadata from these fallback records when stdout has no terminal event.

New workflow tools, SQL tables and role pack bindings use the Bunshin name.
The explicit v29 cutover renames the versioned tables and their
indexes, including FTS. Active tasks, artifacts and checkpoint bytes keep their
identities. Pinned packs normalize their legacy binding on read. Delivered review
buttons and stored interaction IDs continue to resolve. Role profile IDs and
versioned artifact protocols keep their published identities.

Software Coders can trace callers, tests and integration wiring across the bound
repository snapshot. Each parallel Coder works from its own module worktree.
A file-frozen interface is read-only. When an interface and its implementation
share a review-guarded file, the owning Coder may edit the body. The Verifier
checks public behavior against the approved declarations. In planned mode the
sandbox mounts the repository read-only and grants writes to assigned directories.
The role policy lives in `permissions.py`. It translates the assigned worktree,
protected paths, runtime resources and references into mounts for one invocation.
The sandbox launcher and file tools use this policy. Directory mount enforcement
is shared infrastructure in `pal.foundation.bwrap_permissions`.
Host launch code can supply `ReadOnlyBind` declarations through the launcher's
`runtime_mounts` argument. Destinations must be below the runtime's `data`
directory and disjoint from existing mounts. Role packs have no mount authority
through this interface. The role launcher uses it for the LSP Manager's runtime
directory when present. The host starts the LSP Manager and resolves its
language-server executables. The role connects to the mounted Unix socket.
When a Coder owns an individual file in a shared directory, its file tools send
the exact change to an attempt-local editor over an anonymous Unix socket.
Only that editor mounts the shared parent writable under `/tmp/pal/bunshin`
in its private namespace. It checks the pinned filename grant and replaces the
file atomically. The Coder sees the change at the original worktree path. The
process owner reaps the editor with the worker before releasing the worktree.
Verifier tests and immutable inputs remain read-only. Candidate publication
validates the complete delta against the assigned paths.

A software repair receives the complete RepairBill. Its checklist is optional.
On submission the Manager runs the whole local verifier suite in a fresh
read-only sandbox with private build scratch. It binds the passing result to
the candidate contents. An unsuccessful run
returns its output to the same Coder. Use ordinary pytest discovery for Python
corpora or a verifier-owned `run-tests.sh` in the bound corpus for native or
mixed projects. Known non-Python source files require that runner regardless
of the filenames, while ordinary data fixtures can accompany pytest. The script
runs from the repository root, reports all failures
and returns the suite exit status. The precheck has a 240-second execution budget
inside the five-minute submission RPC. A provider with only consumer-side tests or an older corpus
without a runnable suite goes to independent review with an explicit pending
precheck. Final acceptance always belongs to the Verifier.

Owns:
- durable workflow, aggregate, role-session, and worker-process orchestration
- Manager-compiled architecture templates, Family specializations, and
  role-TOML playbooks
- immutable `GraphIR` compilation, module views, and WorkItem ledgers
- producer/checker cycles for planning and for every executable graph node
- graph readiness, reverse finding propagation, replan reuse, and publication
  of the one authored terminal sink
- Bunshin v3 semantic work-checkpoint policy
- fresh runtime schema cutover and archive policy

Software dependency assembly merges the complete accepted Candidate commit
into the consumer's own worktree in dependency order. The producer's
assignment `base_sha` is a delta-validation boundary, not a dependency
transport baseline. Replan can preserve different implementation histories
on top of the same Architecture. Merge ancestry makes replay idempotent;
legacy cherry-picked predecessors can be reconnected only by a content-neutral
merge. For compiled path policies, the assembled tree must match the accepted
products' owned paths, including verifier corpora, without modifying paths
outside their closure. This comparison starts at the durable consumer
checkpoint even if a merge has committed before the Manager restarts.
Conflicts roll back to that checkpoint and retain the existing triage path.

Does not own:
- a second prompt compiler, turn executor, memory recall implementation, or
  tool facade
- channel transport
- capability canonical-path exposure to an LLM

Interaction rule:
- Architect authors one Family-specialized `architect.yaml`. `GraphCompiler`
  validates and compiles it to immutable `GraphIR` plus a source map; it never
  invents an integration, assembly, scenario, or system-verification node
- each Family pins a `graph_satellite.j2` alongside its schema and authoring
  template. That projection explains the Family's authored semantics to its
  execution domain and emits opaque per-node satellite data. Shared graph code
  only validates topology, persists/hash-compares satellites, and carries the
  common workspace policy; it does not interpret Family requirement, scenario,
  contract, or domain fields
- `GraphIR` is immutable node identity, contracts, and topology. Each
  `NodeCycle` owns its semantic producer/checker/repair cursor and exposes the
  next assignment's role and kind. `NodeSchedule` decides dependency readiness,
  fencing, and whether that cursor can retain a node slot. `NodeScheduler`
  materializes runnable work and its dependency baseline; it has no second
  persisted scheduling cursor. `GraphExecution` owns traversal, repair routing,
  replan reuse and overall completion; `WorkflowCoordinator` persists its
  facts and installs/activates the full graph generation. The immutable
  graph can exist while its Epoch remains `STARTING`; installation and the
  pinned preparation request (source epoch and contract) commit together.
  This prepared Epoch belongs to the current Workflow lineage even before
  active linkage. Parent pause/cancel fences compilation and activation;
  resuming replays the same preparation. Normal compilation and recovery
  commit complete membership, carried acceptance receipts, active workflow
  binding and predecessor retirement together. A Git
  carry may rebind checkpoint provenance only for the identical verified
  commit; a changed commit retains the worktree but must be checked again.
- existing `DagNodeRun` states are the durable effect progress and historical
  status projection (queued, process running, quiescing, snapshotting, receipt
  settled, control cleanup). They are not a separate decision about the next
  semantic role or dependency readiness. A settled operational receipt must
  match the accepted `NodeCycle` candidate; disagreement is an invariant
  failure, not permission for another scheduler to advance the graph.
  Recorder, event and outbox formats remain compatible. Workflow completion
  consumes the complete graph's exact accepted candidate/verification receipts
- a workflow pause is an admission fence, not permission to discard a
  committed result. The aggregate's pause request and new role receipt
  admission are fenced in the same SQLite write boundary. An already
  recorded result (including `ROLE_FAILED`) is consumed through its own
  settlement, not retired by pause. Architect, Producer and Verifier
  quiescence/snapshot phases drain while their admitted cycle cursor remains
  alive; the settled result is then paused at its next assignment boundary.
  A failed receipt enters triage; ordinary resume does not resolve that blocker.
  Dependency-repair capture keeps its existing assignment-cancellation boundary:
  freezing a node does not reject a receipt that wins the assignment transaction.
  Such a receipt belongs to the persistent cohort. Cancellation can still
  retire pending work through the exact assignment.
- mechanical control outbox effects are wake-ups for the current aggregate
  control intent. Workflow and epoch projection check that intent and write
  child requests in one transaction, with keys derived from current versions.
  A delayed pause, triage freeze or stale-assignment cleanup cannot retire a
  resumed assignment. An old wake-up for an intent that is current again may
  reconcile that new episode without replaying the old action identity.
- planning is Architect producer -> Architecture Reviewer checker -> Human.
  Every executable graph node, including the authored sink, is a Coder
  producer -> Verifier checker cycle. Software Coders run in parallel from
  accepted contracts; the sink Coder owns the source-level entrypoint and
  composition, while Manager waits for accepted dependency Candidates before
  assembling the sink checker worktree. The sink Verifier owns end-to-end,
  system, and delivery verification
- one module identity owns one reusable worktree and its Coder/Verifier logical
  sessions. The roles share the same Git baseline but have distinct writable
  developer/verifier test directories. Replan preserves the worktree and both
  sessions while name and responsibility stay stable; acceptance is carried
  only when the contract and incoming edges are also unchanged
- logical role sessions are durable data, not resident processes. A
  `RoleProcessShell` materializes an OS process only after acquiring capacity;
  the process owner reaps its child and closes registration, heartbeats and
  worktree occupancy before the next role can materialize. Manager grants node
  capacity. The graph scheduler retains it for the same runnable node across
  producer, verifier and repair attempts. A blocked dependency, pause, human
  wait, backoff or terminal node returns capacity to the shared pool
- Pal and Bunshin use the shared `core.AgentTurnRuntime`; Bunshin supplies only
  host ports, prompt fragments, tool observation hooks, and compaction policy
- `pal.compaction.continuity.v1` shares the resident summary policy: current
  context plus `constraints`, `state`, `decisions`, and `references`. Work
  continues from the persisted checklist, not a second summary task list.
  Compaction emits neither private chain-of-thought nor durable-memory candidates;
  eligible replay prefixes are isolated by the Bunshin logical scope
- Architect and Architecture Reviewer keep complete `task.yaml` authority.
  Manager renders one Family-specialized `architect.yaml`; Architect fills that
  form and submits it through the Manager's pinned schema validator. Reviewer
  submits structured findings. Coder and Module Verifier keep only their bound
  module view, local contract, code, and checklist authority
- the authored sink Coder still receives only its local module view. Manager
  projects whole-graph requirements, scenarios, and entrypoints into a separate
  `SystemDeliveryViewArtifact` visible only to the sink Verifier
- Bunshin Git reads use Manager-authenticated revisions. Coders may read all
  repository paths. Module reviewers inspect owned paths, local tests and
  dependency public contracts
- role profile fragments are playbooks, Manager-derived views are inputs, and
  the WorkItem checklist is the execution driver; none is a second contract
- every family uses the same Architect/Reviewer/Implementation/Verifier graph.
  Architect and Reviewer require profile participants; Implementation and
  Verifier are either both profile-backed or both explicit `null` participants
- role profile and execution harness are separate contracts. Each attempt
  pins the built-in Pal harness. Each role profile chooses its model and
  endpoint independently. Historical receipts keep their original harness
  identity. Drain any active external-harness sessions before upgrading
- the Bunshin compaction clock advances only for successful consumable LLM
  rounds. Provider errors, truncation, `compact_required`, tools, and
  compaction calls do not advance it
- output snapshots remain available while referenced by role L1 or active
  delivery/read pins; source-file edit authority belongs to delivered results
- evidence wrappers retain a tool's public response separately from private
  evidence and reuse that response verbatim, including on operation replay.
  They add only recording/reuse facts. Recording failures retain the lower
  result and distinguish an already-saved record from an uncertain write;
  they never reconstruct a public error from internal structured diagnostics
- sandbox evidence reads go through the role gateway, limited to references in
  the authenticated draft's recorded cases or the exact replayed operation.
  Public-result artifacts use the same byte-storage interface as stdout/stderr
- invocation directories and prepared role-workspace clones are disposable
  session-owned runtime state. A completed or cancelled session deletes them
  after its durable database transition; Manager startup reconciles terminal
  and orphaned spool while preserving active and suspended resumable sessions.
  Terminal workflow cleanup also retires workflow worktrees and artifact-module
  scratch; content-addressed artifacts, audit rows, and deliveries remain
- a new logical role session is durably `uninitialized` until its first
  checkpoint publication is acknowledged by Manager. Process claim/start,
  startup retry exhaustion, and prelaunch cancellation preserve that state.
  The worker writes its initial closed safe point, Manager publishes the
  encrypted file then commits initialization, and only an acknowledgement
  permits LLM/tool work. An interrupted file-before-database publication is
  restored on retry. Active/suspended sessions, including legacy records,
  require their checkpoint and fail closed if it is missing or corrupt; they
  never silently restart fresh. Successful legacy submissions also require
  continuation even if they did not publish a checkpoint
- checkpoint schema v8 stores a non-sensitive routing/fencing header plus one
  authenticated encrypted logical-process payload. Module-owned state is
  serialized behind that envelope; Manager routes it opaquely and only the
  target worker decrypts it. Older plaintext checkpoint schemas are rejected
- the encrypted coroutine payload also owns assignment-local artifact/evidence
  lists, memory candidates, and resource-budget counters. Native-process
  restart restores them only when the Manager input key is unchanged; a new
  semantic assignment mechanically starts those invocation-local fields empty
- checkpoints atomically replace the latest encrypted payload at every closed
  tool-protocol safe point, including role-stage entry, structured terminal
  boundaries, and cooperative restart. A hard crash therefore resumes from
  the latest closed boundary plus durable worktree, checklist, findings, and
  pending Manager input. On rebind or successful receipt replay, session storage
  first reconciles the latest retired PAL attempt's authenticated local output.
  A strictly newer closed point for that session, assignment and fence is
  selected in SQLite; a live or superseded attempt, missing selected checkpoint,
  and an unresolved interaction cannot authorize that promotion. The attempt
  file itself is only a candidate, not another recovery head.
  A role waiting for approval or clarification also
  checkpoints its exact tool-call cursor and completed prefix before exiting.
  Manager selects the encrypted envelope in the same SQLite transaction as
  the wait and its Task delivery. Closing the batch commits the replacement
  envelope and consumes the answer together. A replacement
  worker consumes the answer for the original call and continues the suffix.
  Ambiguous execution after an answer has been claimed requires reconciliation
  before replay. A replacement assignment can normalize the cancelled,
  unclaimed cursor of a superseded assignment; a claimed outcome needs a
  proven closed checkpoint. Pause and triage retain the claimed interaction
  while retiring its attempt. Pause adopts a proven closed boundary when available. The triage
  action can adopt a retired attempt's authenticated
  closed checkpoint and consume the answer in the same transaction, including
  when a successor aggregate reuses the same logical role session. Historical
  cancelled waits that do not own the selected cursor are left alone. Without
  a closed checkpoint the operator must check the tool effect before restarting
  the execution.
- closed tool calls and results enter L1 incrementally. Compaction reads only
  that frozen L1; role contracts, checklists, task fallback, and memory recall
  remain independently projected authority
- Bunshin uses the selected endpoint/model output limit by default. If a response
  reaches that limit, provider-committed tool items continue normally; otherwise
  the harness discards the uncommitted response and forces one bounded file,
  checklist, finding, question, or submit action instead of generic continuation
- compaction retires file authority owned by tool results it removes from L1.
  Output copies survive only when the replacement L1 retains their references
- Bunshin runtime databases older than v29 and valid SQLite databases without
  recognized schema metadata use the resumable archive cutover. Explicit
  profile and family overrides are copied after validation
- legacy workflow state, aliases, managed seed migrations, and plaintext
  checkpoint schemas through v7 are not migrated in place
- Manager records one origin/current delivery binding on the Task, outside
  `task.yaml`, `GraphIR`, workflow payloads, and worker context. Ordinary input
  from another channel never changes it; `rebind_bunshin_task_delivery` changes
  only that reply target. A dead target falls back to a connected recovery
  socket, otherwise the durable notification remains pending
- verified software delivery has one authority and one portable projection:
  Manager pins the accepted sink commit under `refs/bunshin/deliveries/*`, emits
  a content-addressed `git format-patch` from the captured source-snapshot
  commit, replays clean-Git patches with `git am --3way` and synthetic-snapshot
  patches with `git apply` in a temporary checkout, and requires
  the replayed tree to equal the verified tree. The patch is the default user
  delivery and terminal attachment. Workflow worktrees still retire; PRs and
  long-lived local checkouts are optional later publication/debug actions, not
  automatic completion side effects
- declared repo-relative input binding is one fail-closed contract in
  `pal.bunshin.input_binding`. Only reference entries explicitly declared
  repo-relative (a relative `path`, or any path explicitly marked
  `repo_relative: true`) are captured once per workflow into an immutable
  `InputBindingManifest` carrying the source repository HEAD commit and the
  plain SHA-256 of every input, with content stored durably as
  `BoundInputArtifact` blobs. Role workspaces without the repository
  materialize them deterministically at `inputs/<name>/<repo_path>` from the
  durable content — never from the mutable host repository — and re-verify the
  same hashes on every retry, restart, or fenced attempt; repository-including
  workspaces verify the in-repo paths instead. Repo-relative declarations are
  handled exclusively by this binding; ordinary references use host paths.
  Recovery of existing prompt packs removes obsolete host aliases for declared
  inputs and asks the role to recheck any decisions based on those aliases.
  An assignment retry chooses its retained prompt workspace before binding
  inputs or preparing the environment. The subsequent harness binding must
  consume that same prompt and workspace. Repository files are verified in
  place, artifact-style inputs are restored there from durable content, and
  ongoing role work is preserved rather than replaced by a new clone.
  Manager semantic reference names remain fixed. Declared inputs receive a
  deterministic distinct alias if their normalized names collide, and both
  initial and resumed prompts use the same allocation rule. The original
  declaration name stays recorded on the input projection.
  The Manager-owned `inputs`
  workspace root is excluded from candidate snapshots, tree fingerprints, and
  deliverables solely by the first-path-component predicate
  `is_bound_input_path`; worker-authored paths that merely contain an `inputs`
  component elsewhere are ordinary content and are never excluded

## Public workflow control

`control_bunshin_workflow(task?, operation, reason?)` provides `pause`, `resume`,
`cancel`, and `archive`. The task selector keeps its existing unambiguous-Task
resolution; archive includes terminal workflows, the other operations do not.
Pause/cancel remain asynchronous requests. Resume retains paused-workflow recovery
and orphaned-work normalization into triage; it does not resolve blockers.
Archive requires a completed/rejected/cancelled workflow, preserves its Task, and
reports no effect when already archived. Internal owner methods and state-machine
transitions are unchanged. The old public resume/archive tool aliases are retired;
the former public `command` parameter is replaced by `operation`.

Entering `TRIAGE_REQUIRED` journals a notification alongside the existing
control effects, including when only a child node stops. Manager deduplicates
by workflow and entry ID. The Sidecar rechecks the entry before offering a
bounded `<bunshin_triage_event>` to an idle Resident. The observation supplies
context only. It grants no authority to resolve a blocker. A reply can use
the task's own binding, including a frozen scheduled binding. There is no
fallback to the last human conversation.

A busy Resident leaves the observation pending and can still take interactive
cards. A refused admission releases the claim. A saved background checkpoint
allows the Sidecar to acknowledge the observation part and then the delivery.
An uncertain outcome uses the existing uncertain delivery path. Existing
blocked snapshots without an entry event are not replayed on upgrade.

`restart_bunshin_execution` and `resolve_bunshin_triage` remain separate, as do
architecture decisions and Architect answers. `start_bunshin_workflow` remains
direct. After a plan is cancelled before acceptance, its Task can start fresh
planning with `restart_cancelled_plan=true`. The new workflow uses the previous
goal, durable task ledger, and frozen repository-relative inputs. The new
planning pass captures the current source tree. In Git workspaces, both plan
recovery and planned execution restart expose frozen inputs through `/pal/references/`
from workflow-owned runtime storage. Artifact workspaces materialize them under `inputs/`.
`rebind_bunshin_task_delivery` is now indirect: discover/read its contract
and invoke through `call_tool`; its destination selection and Manager binding
validation are unchanged. Main Pal now has 11 authored Bunshin aliases with one
direct tool. The 36 role-only aliases are outside this change.

`BunshinEventPort` covers event readiness, draining, delivery eligibility,
accepted-part lookup, and acknowledgements.
The handler submits `ControlDelivery` directly through `CORE_CONTROL` and
acknowledges each accepted part before settling the event. Failed channel or
manager acknowledgements preserve the pending event and accepted-part ledger.
Manager startup reads prompt logging from the Core snapshot; subsequent changes
arrive through the declared observer. Wakeups use Core's public interface.

The worker's Manager-proxied LLM transport carries an explicit operation
(`generate`, `input_tokens`, or `compact`). Admission binds it to the same
authorized endpoint, validates auxiliary-operation schemas independently, and
rejects absent or unsupported operations before provider submission. Token
counting never becomes generation; native compaction has its own usage
receipt and is not counted as a successful logical generation. Full-replay
official Responses generation stays stateless at the Manager boundary.
The stream RPC is versioned so an older Manager cannot silently turn a new
worker's auxiliary request into generation. Upgrade both generations together.


## General background tasks and managed Git

Direct workflows pin an externally supplied task plan and independent role
bindings. General defaults to no independent verifier; SWE retains its default
verifier. A null checker settles the actual candidate with an explicit
not-required receipt. A null producer waits for a real external product
instead of assigning a worker. Planned workflows can skip independent plan
review while preserving human approval.

General Tasks may choose `workspace.kind=managed_git`. The canonical checkout
is `data/bunshin/general/<semantic-task-name>`, or `proactive/` for the reserved
scheduled Task. Workers edit isolated Git worktrees. A short shared/exclusive
I/O gate serializes foreground local I/O against source capture and promotion.
Publication captures foreground changes, merges disjoint path changes and
preserves both commits on a conflict. The receipt distinguishes the accepted
candidate commit from the promoted canonical commit.

General Direct submission accepts `result_text`, `next_steps`, and
`deliverable_paths`; actual files are extracted from the accepted Git commit.
No independent verification is represented as not required. The ordinary
SWE patch delivery contract remains available.

Worker termination is recorded in the run ledger, not posted as a chat
notification. Only interaction closure and memory review retain role-level
delivery; normal channel output comes from workflow terminal publication.
General Direct defaults to Resident-only results; `result_recipient=channel`
opts into the current Task channel for user delivery. The choice is frozen per
workflow; task interaction bindings remain available independently. General
file delivery remains explicit through deliverable paths. Scheduled
Proactive channel output is text-only, with follow-ups and file references
kept in the durable handoff instead of attached to the channel. Previously
queued scheduled packets are projected from the accepted receipt before send,
without changing their original row identity or part acknowledgements. A legacy
role-only notice with no user action is suppressed, not recorded as delivered.
The durable background inbox carries General and scheduled terminal results to
Resident independently of its active conversation. Channel confirmation and
resident consumption have separate records. A terminal event may close an
interaction even when no result is destined for a channel. An uncertain
card closure still requires a Manager receipt, but cannot turn a discarded
or resident-only result into an uncertain channel delivery. Retrying a lost
Manager receipt does not send the card again.

The runtime upgrade is an offline
v31-to-v32 migration, including proactive business-data import and compatibility
links. Perform it using `pal setup --upgrade --runtime-root <dir>` with the host
and manager stopped. A resident host restart is required for the new handoff
path.

### Native Manager checkpoint authentication boundary

A Manager started with the selected Native model profile binds one
versioned `RoleCheckpointOpener` before catalog/bootstrap work. The
same owner is passed to the repository, role-session storage and
transaction-bound repository views. It uses the existing v8 Fernet
envelope and deployment-local purpose-separated master key. Native
validation reads an existing key only, checks the canonical v8
public header and authenticated identity fields, and also validates
the runtime-snapshot schema/header, exact matching coroutine identity
and object-shaped module envelope before releasing plaintext. The
version-6 native contract includes keyless public-header admission,
fixed current-file custody (read, publication, inventory and terminal
retirement), and sealing of the already validated role record. It refuses
earlier ABI versions.
The selected Manager passes the same owner to its checkpoint store,
so raw SQLite heads and current-file records are admitted before Python
JSON materialization. The Native current-file reader and atomic publisher
operate only on the exact session-bound `current.json` under the runtime
root. They do not choose an arbitrary destination or change the Manager's
session/sequence/fencing rules. Publication or retirement failure carries explicit
not-applied, committed, or unknown extent; no retry or fallback is hidden.
Inventory is a detached ordered observation, not lifecycle authority:
the existing Manager still selects non-resumable sessions from SQLite.
Retirement does not recursively remove directories or delete an
unrelated file, and a substituted physical entry refuses the operation. Duplicate member
lexemes and noncanonical identities are refused; a public admission
receipt is not authentication of the ciphertext. The selected Python
facade only converts the detached JSON receipt and typed diagnostics;
it no longer calls the legacy public or private domain validators.
Opaque private/module values retain
their original JSON numeric domain and are never normalized to a
binary64 representation. Fencing, interaction authorization and
durable checkpoint-selection rules are unchanged. The selected role
runtime also retains this exact codec in its bundle. It encrypts and
authenticates the existing v8 data using the already provisioned
runtime key; it never creates a replacement key or changes worker
file/acknowledgement custody. Invalid private identity, snapshot, or
noncanonical counters return typed refusal before sealing.

This is a Manager-side data authentication migration, not a change
to role scheduling, execution, replay authorization or sandbox
permissions. Worker sealing and the explicitly portable Manager
retain their existing implementation; native admission failure never
falls back to it.


### Native Manager Memory proposal source observation

The selected Manager also binds the native source validator before
catalog/bootstrap work, without a per-operation portable fallback.
The source is limited to the existing workflow/task, optional epoch
and node identities and the accepted-node predicate. The C++ owner
observes the current canonical schema-32 Bunshin aggregate snapshots
in a single read-only SQLite transaction; it refuses missing or
malformed rows, stale/superseded/cancelled nodes, mismatched ownership,
epoch or task, and unconfirmed storage. The existing archive-cutover
marker and physical data/database identity are checked before and
after the observation. The owner never creates a schema, opens a
source-provided path, writes a row or replays a request. Opaque
unrelated JSON values do not participate in its decision.

The explicit portable Manager retains its existing predicate. The
human Memory-review producer-verification RPC continues to return
its existing boolean; native storage and contract failures retain
typed diagnostic evidence. This is an observation of one committed
snapshot, not a new commit/approval authorization or a change to
the common resident's unbound-source refusal.

## Resident facade import custody

The resident facade reads the passive snapshot schema directly from
`pal.memory.persistence.contracts`. Loading Manager capabilities must
leave the legacy snapshot coordinator and journal unopened. The Python
event source and control event handler load only when registering the
older Python host. The installed host consumes the native event facade.

The first-party Bunshin manifest declares the generation-owned resident
facade modules (`capabilities`, `source`, `interactions`,
`workflow_capabilities`, `service`) rather than the entire `pal.bunshin`
package as reloadable import prefixes. The wrapper and those facade
modules are refreshed by the existing PluginHost lifecycle, and the
Manager remains an independently restarted process. Shared protocol,
Role data contracts, native bindings and other package identities can be
held by resident consumers and must not be erased from the interpreter's
module cache on this attach/reattach. Code changes to such shared resident
contracts require their owning runtime's activation boundary; Manager
code is loaded by the replacement process. This neither changes a tool
surface nor adds any RPC or execution authority.

### Manager web broker

The role gateway still checks the assignment and the Manager still checks
its capability allowlist. The web host binds only the singleton external
reads `op_web_search` and `op_browser_read` from the plugins' decorated
contracts. It has no execution registry or resident. The browser provider
retains its own sidecar. The broker forwards the run scope, validates input
strictly and joins pending workers before closing the browser and database.

### Native resident tools

To enable the public tools, list `pal.plugins_builtin.bunshin.native_tools`
in the main root's `config/native_tool_providers.json`. With a matching
enabled first-party Bunshin declaration the installed C++ bootstrap selects
the owning entry point. The plugin starts one isolated Manager, verifies
its PID and native contracts, and joins the child on rollback or shutdown.
A live incumbent refuses this attachment. The child handles SIGTERM by
draining workers before closing the Manager and role sockets.

Each native role process runs one admitted attempt. During a graceful stop
the Manager stops admitting work, keeps the role gateway open and waits for
the attempt and its durable settlement. The existing drain deadline still
applies. Explicit cancellation continues through the role channel. Only
workers with a restart control path receive a restart request. A control
failure wakes the Manager and propagates after endpoint cleanup.

Tool evaluation and mounts without an admitted owner borrow an existing
native Manager via RPC. They cannot attach, replace or shut it down. A
disabled plugin rejects ordinary mounting. The installed resident can
reserve its frozen direct declaration from `native_direct.json` without
importing the plugin. Explicit enable checks the role and removal
guards before starting the Manager. A borrowed mount cannot upgrade
its authority.

When `pal.plugins.native_tools` is also configured, the installed
resident supports attach, detach, reload, enable and disable through
the existing indirect management action. Finish open task cards and
await delivery receipts before withdrawal. A busy refusal leaves the
Manager and its card tokens in place. A successful reload starts a
fresh Manager after the old poll and registration retire. A failure
after committed withdrawal is reported as such. See the
[resident publication rules](../../../src/bootstrap/README.md).

The four borrowed query aliases are `read_bunshin_catalog`, `search_bunshin_tasks`,
`read_bunshin_task_status` and `read_bunshin_task_result`. The existing
public provider owns selectors, task ledger queries and result projection.
Catalog and status use Manager RPC. Role workers retain their separate
`pal.bunshin.native_tools` assignment-scoped provider. Only the owner registers writes. It exposes
`start_bunshin_workflow` directly. The other eight actions are available
through `call_tool` for control, restart, triage, question answers, delivery
rebinding, external products, artifacts and manual architecture decisions.

Every write requires a current turn binding. The facade resolves public
selectors, and the Manager handles the mutation and scheduler wake in
one RPC. An unconfirmed receipt requires reconciliation before another
attempt. Losing conversation delivery does not undo a durable write.
External products can use the waiting node or plan revision without a
private workflow ID. The Manager still verifies ownership and generation.
The resident can rebind to the current reply target. A different endpoint
requires a live channel default route, currently unavailable on this mount.

### Public native workflow queries

The native tool facade asks the attached Manager for task searches,
actor-scoped selectors, external product ownership and artifact aliases.
The Manager advertises `pal.bunshin.queries.v1` in its health receipt.
An older Manager may drain through its original lifecycle contract.
A native mount requires the query protocol before publishing tools.
The worker gateway does not expose these methods.

The facade uses the same Manager for task status and result polling.
A rejected selector is an input failure. A lost or malformed lookup
prevents submission. Once a write is submitted, an uncertain reply still
requires reconciliation. The resident never creates a local workflow
service to retry either operation. Workflow projections, including any
rebuild during ledger search, stay with the Manager.
