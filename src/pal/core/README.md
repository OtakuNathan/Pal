# core

The Python ownership notes below describe the historical in-process runtime.
The installed resident uses the independent native graph. Its Python composition
fixtures live under `tests/legacy_host/`. Keep the historical turn executor,
prompt compiler, compaction tickets, lifecycle and timer implementations,
and resident state there. `pal.core.contracts` exposes `PendingControlRequest`
for the control facade. Importing it must not initialize the Python resident
or its state. See `../bootstrap/README.md`.

Owns:
- event main loop
- turn coordination
- turn computation suspend/resume
- minimal runtime-owned state
- subsystem orchestration
- module lifecycle governance
- generic local-control admission, dispatch, query, delivery and context-change coordination
- one-shot timer events, cancellation and main-loop wakeups
- registry ownership for visibility and mount policy
- prompt fragment registry and prompt assembly seam
- the shared `AgentTurnRuntime` prompt/turn-execution kernel used by Pal and
  Bunshin hosts
- compaction coordination: LLM produces a validated candidate; Memory owns capture, atomic installation and recovery
- stagnation guard orchestration; unchanged consecutive `search_tools` results
  receive a second-call reminder, without changing the guard's observation or
  termination threshold. Finalization retains tool schemas and tool choice;
  its directive appends chronologically while execution authority remains
  revoked and returned tool calls are replaced by a text fallback
  Native resident and transient native turns own their bounded result-digest
  stagnation windows in C++; the Facade submits canonical authored facts
  and receives repeat advice in the same typed verdict. Current resident
  images latch a termination recommendation only on a joined tool-result
  receipt in the generated TurnProgram; the effect Facade consumes its
  round mode for the prompt and fallback, without owning the transition.
- module runtime-state orchestration: deterministic snapshot/restore order,
  reverse-order whole-runtime reset, exact incarnation checks, and encrypted
  composite envelopes

Does not own:
- durable truth
- direct database access
- side effects
- plugin implementations
- module-specific slash-command parsing, presentation and business effects
- cache-reminder policy, timers, buttons or configuration
- failure recovery policy, prompts and memory records
- module schedule calculation or Dreaming failure handoff policy
- capability invocation mechanics

Exposes:
- `PalCore`
- `TurnManager`
- `MainLoop`
- `EventDispatcher`
- event and handler registries
- `PromptFragmentRegistry`
  Native bootstrap binds its resident-affine contribution identity owner;
  the Python adapter retains the actual provider callback objects only.
- `AgentTurnRuntime`
- `CoreControlRuntime` through the typed `CORE_CONTROL` port
- `TimerScopePort` and `TimerHandlePort` for owned, cancellable timer events
- mailbox and turn-effect contracts

Interaction rule:
- failure recovery presents a maintenance tool call once, identified by its
  call ID; repeated calls remain separate even when their text is identical.
  User-facing LLM failures place the cause in the failure owner's `Blocker`
  field rather than prepending a second copy to that feedback
- A runtime has exactly one resident governance center: `NativeCoreHost` in
  the native package or `PalCore` in the portable/rollback implementation.
- module-owned commands and button callbacks use declared action handlers;
  Core's own orchestration commands use the same registry. Ordinary control
  requests need no dialogue turn; `/btw` explicitly starts a temporary turn.
  See [Control](../control/README.md) for registration and delivery contracts
- timer expiry only enqueues a callback event; the main loop executes it.
  A module declares its `timer_scope` so withdrawal cancels pending and already
  queued events. Business-specific deadlines stay with their module
- pending control requests register their own expiry events. Renewal replaces
  the previous timer; executing requests suspend expiry. Core does not scan
  confirmation lists or parse timestamp strings on each loop iteration
- all channel input enters one resident mailbox and one L1/execution lifetime;
  channels select only the response transport and never create a persona,
  conversation, or execution scope
- Pal and Bunshin supply host policy and ports to the same `AgentTurnRuntime`;
  they do not maintain separate prompt compilers or turn executors
- `TurnExecutor` exposes owner-local prepared LLM rounds for hosts that separate
  `Generate` from `Accept`. The same production compiler, generation stream and
  projection acceptance are used; deferred generation exposes no canonical
  assistant/tool authority until acceptance. The host must release an abandoned
  round, which retires only that round's projection resource, not its successor.
  Current native images own the private resource lifecycle and submission/join
  evidence through a generated Jacquard RoundResource; the facade owns only
  its actual authored request, response and projection resources.
  `ExternalTurnContext` owns business-effect state without a Python `TurnProgram`;
  external schedulers can invoke the same Execution effect and explicitly seal
  the finished batch rather than letting a Python effect advance the schedule.
  Current native images also supply the round, accepted call extent/index,
  sequence and exact seal resource; the facade retains derived debug/prompt
  views and its Python-authored publication resources, not independent
  progression authority.
- `NativeResidentBridge` is the owner-loop transport for a Portal native
  session. C++ owns admission/effect sequencing and signals a bounded mailbox
  through its wake descriptor; `NativeRoundEffects` retains prepared rounds and
  original channel/internal observations, runs the real business effects, and
  returns one terminal for each native attempt. Neither constructs `PalCore`,
  `MainLoop` or a Python `TurnProgram`. The transitional `NativeCoreHost` mounts
  the real `CORE_CONTROL`, existing module registry and business owners. Native
  claims govern idle/configuration/context changes, maintenance, reset and
  temporary turns; `/btw` uses a transient native resident and read-only
  borrowed services. No sidecar implementation is brought into the resident.
  Public `pal run` now requires the independent native executable. This
  mixed host remains a comparison fixture.
- `NativeTimerScheduler` provides the same module-owned timer scope using native
  FF/libuv deadlines and exact one-shot cancellation/stop receipts. It retains
  only owner-local callbacks and module-incarnation guards; the native receipt
  slot is held until the callback is started or withdrawn. Pending control
  requests depend on that timer-scope contract rather than the old main loop.
- Built-in event sources offer optional `BoundedEventSource.drain_bounded`
  capacity before transferring their events. Legacy plugin sources retain the
  existing source contract, and resident-side Bunshin event draining still
  goes through its RPC provider.
- automatic compaction is requested only by the real model context-budget
  path; host clocks annotate snapshots but never trigger fixed-round compact
- the immutable captured history is compaction's sole semantic input. Native
  strategies may prospectively include a continuous completed RIGHT prefix;
  pending RIGHT content stays outside capture and unchanged at install.
  Provider projections, recall caches, and role anchors are not parallel truth sources
- accepted reasoning and native continuation survive turn closure and restart
  until explicit LEFT compaction. Crash recovery repairs unfinished or invalid
  protocol without fabricating tool results
- projection send receipts prove request admission only. Accepted L1 messages,
  including their replay envelopes, are the sole response authority; native
  projection material derives from them after finalization, with tool ids,
  names and arguments checked against the accepted semantic parts
- one logical turn may create at most three compact generations. Semantic
  generation gets three attempts before that compact RPC fails with memory
  unchanged. The prompt plus local validator cap visible checkpoint JSON at
  half the selected input budget or the absolute 20,000-token ceiling,
  whichever is smaller, while preserving provider-declared model reasoning
  headroom
- one shared continuity policy owns schema, prompt, validation and full rendering.
  Host adapters retain only task-source semantics, clocks, and memory-candidate policy;
  replay keeps the original generation settings and appends a user compaction request
- compaction attempts retain full private diagnostics. A successful retry does
  not emit an error notice; terminal failures and failed post-commit work expose
  a concise cause with the run's service-log reference
- `Execution` is the only official invocation plane
- `Pal` should call capabilities through `PalCore -> Execution`
- turn computations yield effect requests and are resumed by `PalCore`
- `MainLoop` drains mailbox-backed sources after async wakeups rather than
  pulling module-private queues on an idle timer
- resident chat and background completion turns share the
  synchronous reducer in `tests/legacy_host/scheduling.py`. Ownership lasts through
  task teardown, including post-commit I/O and cancellation. Resident background
  completion yields to queued user input; scheduled Proactive workflows do not
  acquire this resident slot.
- scheduler phases and orthogonal admission barriers are the authority for
  resident admission. `/btw` reads a captured immutable L in its transient
  branch and does not claim the resident writer slot. See
  [resident scheduling](../../../docs/core_turn_scheduling.md) for the model,
  transition boundaries and verification scope.
- resident reset interrupts the active turn, preserves already queued channel
  messages, and resets module-owned runtime state through their registered
  runtime-state ports before the same mailbox resumes
- modules may register ports, event sources, providers, and introspection
  surfaces with `PalCore`
- `register_with_core(...)` is also the hydration seam for Capability Forest
  subtree generation
- `PalCore` governs subtree mount/detach/reattach, but `Execution` physically
  stores and dispatches those subtrees
- modules must not directly call other modules' runtime, service, or repository
  implementations
- `PalCore` does not supervise OS processes; that belongs to `supervisor`

System display notifications share `MainContext.core_event_bus`; the former
`turn_event_bus` name aliases it. See [Core system observations](../../../docs/pal_core_events.md)
for topics, snapshots and plugin mailbox subscriptions.

Background modules use `CORE_CONTROL` for admission, turn execution, interruption
cleanup and diagnostics. Core retains the scheduler and the owning module's
background-work lease, without holding a process-wide reader for the whole turn;
module handlers retain their own run records and task cleanup. Only registered
timer events determine timed wakeups; Core does not probe event sources or name
individual scheduling services.

Package completion turns use the generic resident background admission and
task lifecycle. The module submits its internal `BackgroundObservation` through
`CORE_CONTROL.offer_background_observation`; a host may run the shared Python
observation program or a native effect schedule. Refusal leaves the source's
observation available for retry, while a stop requests cancellation without
discarding the joined outcome. Modules can capture an
active turn's immutable delivery binding through `CORE_CONTROL`; they never
edit the active-turn registry or initialize L1 independently. Cancellation before
the first coroutine step still completes the Core lease and module bookkeeping.

Reset dispatches through the resident history owner or registered runtime-state
ports. Execution history binding and turn initialization are required contracts;
projection retirement uses the LLM's declared optional projection port.

A Memory turn that cannot close remains registered as pending teardown. Core
still cancels the producer, records the cause, and retries that close before
admitting another resident writer. Successful Memory closure releases the
retained record; an explicit successful reset also clears obsolete teardown.
No close error is silently converted into successful cleanup.

Module publication is a generic, generation-owned notification seam. Consumers
can subscribe through `ModuleHandle.module_observer`; subscription replays the
currently published modules and withdrawal retires that exact owner. Core has
no Skill-specific registration calls. The LLM module supplies immutable turn
settings and output budgets; Core adds host logging policy to that snapshot.

Local control handlers and semantic observer callbacks retain the shared
lifecycle lease until completion. Dispatch rechecks the captured registration
after admission, so queued work cannot execute a retired generation. Core's tool
forwarder delegates lifecycle admission to the tool's declared access policy.
Interruption and reset coordinate their own shutdown and admission paths, so
they do not wait behind an outer shared lease before stopping active work.

Capability refresh stages a replacement without withdrawing the old registry
surface first. A rejected publication restores the previous compiled surface
with fresh admission tokens; a saved object reference is not a rollback.

Background work declares its exact module handle, or `owner=None` for resident
work such as package completion. An active owner cannot unload until its work
finishes or is interrupted. Tools inside that turn retain their own shared,
exclusive or owner-managed lifecycle admission. Task completion releases the
module even when cancellation precedes the coroutine's first step.

Reset's admission barrier is owned from setup through notifications and state
reset. Finalization retires only that barrier and drains even repeated
cancellation before queued work resumes; another shutdown owner stays intact.

Timer scopes bind to their module registration, and ordinary event handlers
capture the publishing module handle. Immediately before invoking a callback,
Core checks that the registration is still current and mounted. Withdrawn or
replaced registrations are skipped once, without replaying the event into the
replacement. Logical unload marks the handle before resource cleanup starts,
including when cleanup is retained for retry.

These are entry checks. A callback that has already begun retains its ordinary
coroutine behavior; unloading neither cancels it nor waits for it to return.

Module registration and event-source names use the production ownership reducer
in `registration_state.py`. A new owner cannot replace an occupied name;
withdrawal checks the original handle/source identity. PluginScope advances the
registration state through publication, withdrawal and private cleanup, so an
unclaimed attempt or an old cleanup retry cannot withdraw the current owner.
The same reducer generates the relation imported by the checked TLA+ model. See
[registration ownership](../../../docs/module_registration.md) for the state
map, model/runtime correspondence and verification limits.

`CORE_CONTROL.retain_modules` supplies exact-generation leases for module-owned
background jobs that do not create conversation turns. Completion/cancellation
releases those owners after worker cleanup. Generic module quiescence runs before
plugin teardown; data migration and publication remain with Memory.

Memory maintenance admission returns an opaque owner token. Sleep publication and
release require that exact token. Core checks release inside the admission lock;
a delayed original close or recovery snapshot cannot release a later admission.
Core owns this coordination identity; Memory still owns publication and sleep policy.

### Startup configuration ownership

Native composition retains a single immutable C++ configuration owner
for the resident lifetime. The Python `RuntimeConfig` is a detached
frozen startup value, not a second mutable authority. The owner preserves
the TOML load receipt, default policy and field diagnostics. A new
resident reads a new configuration revision; changing the file does
not mutate an existing owner's values.

### Native module name roster

Native bootstrap selects `NativeModuleRegistry`, which binds the native
ordered roster through Portal. The C++ owner issues monotonically
increasing generation tickets and decides all name claims, duplicate
refusals, membership and exact withdrawals. The language adapter owns
opaque ModuleHandle payloads keyed by separate binding tokens, not a
second module-name index. Its `modules` projection is a detached,
insertion-ordered view of the native receipt.

The serialized Python boundary retains a lock only for the receipt and
opaque callback binding transaction while the existing plugin lifecycle
worker is still Python; no mutex is part of the native resident roster.
Name-release does not revoke or acquire external execution permissions.
ModuleHandle lifecycle state and plugin cleanup/projection logic remain
separate owners to migrate. The Jacquard relative ownership relation
matches the independent legacy ownership reducer, and the native
formal verifier covers duplicate claim, stale withdrawal and ticket
reuse.

The same native module roster now owns each registered generation's
background-work admission gate. A work lease carries the exact module
generation ticket and a native-issued work token. Retirement and name
withdrawal refuse while any token is live, including direct roster
withdrawal. Closing a token is idempotent; a removed generation cannot
resume or acquire work, or close a token from its replacement. The
registered handle's Python work facade contains only the native ticket,
not a Python set or lock. Unregistered candidates retain their portable
gate until adoption; adoption atomically fences that candidate before
publishing the new native facade and refuses active or foreign-owned
candidates. A failed adoption reports and restores/retains the exact
ownership evidence.

The generated ModuleBackgroundPhase relation and bounded lifetime
model in `experiments/native_core/spec/check_module_background.py`
check retired admission, busy retirement/withdrawal and stale closes.
They do not specify what background callbacks do. The existing
callback behavior and authorization are unchanged.

### Native module publication and compensation

Root Native bootstrap selects `NativeModulePublications`. The
C++ publication owner retains ordered committed module and observer
identities, exact admission-token identity, pending compensation
steps and the active transaction. It offers detached, ordered
callback plans through Portal; the Python boundary binds only the
existing handle and observer objects and acknowledges the exact
attempted prefix/phase. A failed publication cannot replace the
committed projection. A successful compensating withdrawal is not
repeated merely because restoration failed; a retiring observer or
module discards restoration through the explicit native transition
and retains unfinished cleanup. Original callback errors (including
cancellation) remain visible. A missing batch receipt retains the
active plan without automatic replay.

Reentrant mutations while a callback plan is in flight receive an
explicit busy refusal; committed read views remain available. This
makes the transaction boundary explicit instead of relying on nested
mutation under a recursive lock. The serialized Python adapter lock
only covers its opaque bindings and synchronous callbacks; the
standalone owner is thread-affine. The Jacquard publication and
compensation relations and their bounded safety models are verified
by `experiments/native_core/spec/check_module_publication.py`.
Neither the observer business operations nor external authorization
are changed.

### Native administrative module lifecycle

The root native composition binds `NativeLifecycleDirectory`;
`NativeCoreHost` requires it and no longer constructs the legacy
ModuleLifecycle business owner. Native owns ordered lifecycle-owner
bindings, explicit module-to-owner mappings, exact operation
selection, and the detached-module status ledger. It validates the
normalized module identity, ordered membership result prefix, and
the exact selected owner/ticket before accepting a settlement.
Only successful existing detach/reattach receipts update the ledger.

The Python extension boundary retains the original administrative
callback objects and executes their declared methods. An active
operation pins its exact owner snapshot even if another registration
replaces it during a callback; no adapter lock is held across that
callback. Same-module reentrant requests explicitly refuse busy;
independent mutations remain available. Failed, stale and foreign
receipts do not report detached state changes. A callback or
conversion exception remains visible rather than being retried
automatically. The generated relation and bounded model are
verified by `experiments/native_core/spec/check_module_lifecycle.py`.
Capability mounting, underlying plugin implementation and
authorization remain their existing contracts.

### Historical programs and active contracts

The installed resident owns the dialogue and background turn loops.
The previous Python generators and prompt provider live in
`tests/legacy_host/turn_programs.py` and `tests/legacy_host/prompt.py`.
The independent reference child loads its own legacy registration.
`pal.core.prompt` remains the maintenance skill's stable source for
static policy text. `pal.core.turns` still defines effect values,
continuation data and result helpers consumed by failure and control
interfaces. It does not provide a runnable generation loop.
