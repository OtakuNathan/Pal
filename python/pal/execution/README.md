# execution

> Historical pilot flag names in this document refer to explicit differential
> test inputs. Default Native startup rejects ambient pilot overrides;
> they are not runtime configuration switches.

Owns:
- capability forest
- immutable, generation-scoped tool registry
- `ToolGuidance.search_terms`: internal reviewed action/object synonyms. Legacy
  `search_objects` remains supported. `search_enum_fields` explicitly selects
  operation enum properties; unrelated format/value enums are not indexed.
  Within an explicit owner domain, affirmative purpose and authored auxiliary
  terms/intents rank candidates without action/object gates. Without a domain,
  exact aliases and conservative keyword matches precede purpose fallback,
  which requires at least two positive term matches. Negative-use prose is not
  positive retrieval evidence. Vocabulary survives worker
  serialization, stays out of model-facing contracts/results, and contributes
  to the immutable registry fingerprint.
- O(1) bound action dispatch index
- plugin registration surface
- the only side-effect execution boundary

Does not own:
- conversation state
- durable truth
- control decisions
- channel transport

Exposes:
- `CapabilityDescriptor`
- `CapabilityCall`
- `CapabilityResult`
- `ExecutionRuntime`
- `mounted_file_editor.with_mounted_file_editor` attaches an editor for exact
  file grants to a sandbox invocation. File tools use its private channel for
  atomic updates while the worker's view of the parent directory stays read-only.

Infrastructure provider references use `<owner_module_id>:<local_name>`. Claims
validate the namespace and reject occupied names under the registry lock;
replacement requires an explicit expected instance, and stale release cannot
remove it. L3 providers are owned and selected by Memory rather than registered
again as Execution infrastructure.

Notes:
- File registry, logical state, and read/write adapters share passive
  wire values, status codes, range bounds, fingerprints and result
  presentation in `file_tool_contracts.py`. This includes registry wire
  values, retained-result presentation, read/write input preparation
  with the existing caller-supplied resolver, and line-offset helpers.
  These definitions do not acquire an owner or perform file I/O on their
  own; original import names remain aliases. Transport, authorization,
  execution and effect interpretation remain at their existing owners.
- Portable and native file-text adapters share the passive input validation,
  detached plan DTO/decoder, batch failure and receipt presentation in
  `file_edit_contracts.py`. The async presentation adapter consumes these
  same contracts directly, not a high-level FileRead/Write/EditTool or
  registry implementation. The contracts do not read files or admit
  access; legacy import names remain aliases for compatibility.
- The native wheel selects the highest declared execution-owner prefix and
  supported snapshot owners at composition. Explicit native pilot variables
  select the differential matrix instead, including intentional zeroes.
  The profile remains fixed for the resident lifetime.
- `Execution` is the physical owner of the unified Capability Forest
- capability lifecycle and Manager dispatch use `canonical_path + target_id`
  internally; canonical paths are never an LLM invocation surface
- each attach or detach compiles forest, bindings, aliases, search records, and
  provider contracts into one `ToolRegistryGeneration`, then atomically swaps
  one pointer
- native bootstrap can explicitly select `PAL_NATIVE_EXECUTION_PILOT=1`.
  The selected immutable dispatch port resolves aliases/modes (including
  exact native-function exposure), canonical bindings and available targets
  using the native generation's typed slot receipts. Descriptive Python
  maps remain for discovery; callback admission and validation still use
  the existing contracts and lifecycle fence. Mount/unmount and private
  scoped generation construction preserve the selected backend.
- native bootstrap can explicitly select `PAL_NATIVE_EXECUTION_GATE_PILOT=1`
  for both the native route index and FF-owned lifecycle fence. Its
  owner-local queues, writer preference and one-use tickets replace the
  Python condition and acquisition thread-pool waits. Python compatibility
  callers still own callback validation, binding revocation and actual
  worker drain. The same admitted host gate survives extension adoption
  and is explicitly closed at host shutdown.
- `PAL_NATIVE_EXECUTION_REGISTRY_PILOT=1` selects those two ports plus
  the native registry authority. Revision CAS, activating prepared mounts
  and irreversible withdrawal share one FF command. The Python compiler
  retains immutable callback/schema/metadata payloads and their publication
  lock, not a second mount liveness bit. Ordinary guarded invocations
  check the captured mount identity in the grant operation. Extension
  staging cannot retire the current mount; restoration uses fresh
  identities and the current revision. A private snapshot on the
  selected owner does not publish a new host generation.
- `PAL_NATIVE_EXECUTION_WORKER_PILOT=1` additionally selects the native
  worker lifecycle. A synchronous callback offloaded from an async call
  gets a native reservation and must claim before handler entry; the
  owner refuses release of its pinned parent lease until an exact
  terminal observation from the actual executor Future. Cancellation
  does not imply completion. Queued executor refusal, skipped callback,
  returned value and raised failure settle distinctly. Python still owns
  the executor, raw payload and result normalization; notification carries
  only readiness, never an unredacted exception.
- `PAL_NATIVE_EXECUTION_RESULT_PILOT=1` selects native immutable result
  policy for captured registry records. The native receipt determines
  missing receipt, failure/rejection, valid-output effect and the
  validation-failure effect/retry branch. Authored Pydantic/MCP
  validation still runs exactly once when required; no native decision
  reinterprets actual owner effects or discards explicit retry guidance.
  Cached immutable receipts contain no handler output or operation
  identity. Handler text, error redaction, output delivery and L1
  publication remain existing effects.
- `PAL_NATIVE_EXECUTION_OUTPUT_PILOT=1` additionally selects native
  character-budget geometry and metadata field selection. Only
  numeric Unicode code-point offsets and discrete facts cross Portal.
  The exact rendered preview projects file proof fragments; truncated
  delivery discards inherited/complete authority and malformed proof
  is explicitly refused without losing the operation result.
  Original text, snapshot I/O and lifetime, redaction and serialization
  remain with their existing owners.
- the optional native discovery catalog owns immutable compiled search,
  provider and read-tool schema projections and filters the exact captured
  generation. Python lexical ranking reads a limited metadata view; full
  projections are materialized only for selected results or compatibility
  consumers. With the rank pilot, C++ owns keyword, purpose, intent and
  spelling-recovery ranking; Python retains tokenizer inputs, authored
  validation and selected-result rendering. Provider batches use one typed Portal operation, then reuse
  the lazily frozen compatibility schema view for that generation. Authored
  validation and the invocation admission boundary remain unchanged.
- the logical-state pilot moves semantic input clocks, result-owned file
  grants, mutation snapshots, turn contexts and per-request visibility into
  the existing FF owner lane. Logical snapshot bundle restore keeps the
  selected backend and publishes one exact detached candidate; no Python
  logical state map or lock survives on that path.
- the standalone file-core exporter includes the same native logical reducer,
  Lease owner cell, Portal declarations/converters/method bodies and Jacquard
  models used by the resident, together with the portable Python adapter.
  A standalone Worker supplies its own FF lane; it does not redefine grant
  policy. `FileRegistry` can select `NativeFileRegistry`: revision CAS,
  staged proofs, immutable result identities, irreversible retirement,
  visibility and one-use running tickets then live in Lease cells on the
  same FF lane. A sync cannot replace the grant store during an admitted
  file handler. Failed candidates are retired before refusal and publication
  replaces the whole checked candidate. The adapter has no authority map.
  The native registry's complete synchronous call is protected by the shared
  FF lifecycle gate through Portal. Its FF via/awaitable grant never waits
  on the owner; the ABI caller alone waits. A native caller pin lasts through
  the actual callback and its exact release, with a separate reserved release
  slot and prebuilt FF task. Modern `FileRegistry` creates no Python lock.
  The Python reference remains available; an explicit logical backend factory
  also supports the earlier grant-only seam. Synchronous file algorithms,
  their thread-pool adapter and OS/CAS stripes are still compatibility
  responsibilities. The added allocation/indeterminate/unavailable
  codes preserve existing numeric statuses and let a lane quarantine an
  accepted STL failure without reporting empty successful authority.
- `PAL_NATIVE_EXECUTION_SNAPSHOT_PILOT=1` also selects native snapshot
  ownership on that lane. Typed file identities and owner categories,
  pending delivery, atomic successor transfer, restore pins and exact
  retirement tickets are authoritative in C++. FF/libuv jobs own native
  capture, bounded stream-file copy, OpenSSL SHA-256, preview read pins,
  exact retirement and exclusive restore orphan sweep. Python keeps
  legacy path prevalidation, history listener registration and presentation.
  Ordinary retention cannot recreate a retired identity. The portable checkpoint format and sidecar
  boundary are unchanged.
- lifecycle protection lasts until a synchronous handler's worker exits.
  Cancellation waits for that exit before propagating; repeated cancellation
  cannot release the fence early, and cancelled queued handlers do not start
- every LLM-facing tool has one generation-wide unique alias; direct tools and
  explicit `native_function` opt-ins expose complete schemas in the tool window.
  Other indirect tools are discovered with `search_tools`, inspected with
  `man_tool` when contract information is missing, and invoked through `call_tool`
- Pal-owned tools bind strict Pydantic v2 input/output models, `ToolGuidance`,
  machine execution semantics, examples, and the handler in one immutable
  registry record. Provider descriptions and search documents are compiled
  from guidance; capability authors do not maintain parallel prose fields
- input serialization preserves declared defaults inside nested lists and
  objects, explicit nulls, and false/zero values; only unset null sentinels
  are omitted
- guidance may name likely next tools. Compilation renders the actual direct,
  native-function or indirect route for the current surface. Unknown hints on
  non-detachable first-party tools fail compilation unless explicitly permitted.
  Missing optional or role-scoped hints are omitted from model descriptions;
  their authored relations remain available for future registry generations
- invocation returns a discriminated `complete`, `rejected`, or
  `failed` result; actual effect and retry decisions remain typed local facts.
  Ordinary complete results render no metadata; only result-specific guidance,
  exceptional effects, delivery faults, and failures add a suffix. L1 retains
  the known effect independently of what the provider sees.
- each tool/provider owns its failure presentation at its execution exit:
  a concise cause, an observed effect receipt and result-specific recovery.
  The provider must give a recovery instruction or a validated action for
  each failure. Registration does not accept generic recovery prose.
  Execution preserves that text and those facts; it does not append private
  structured diagnostics to a provider's message. Unexpected dispatch faults
  use an Execution-owned fallback with unknown effect and reconciliation first.
  Core delivers the resulting tool text without deriving business recovery
- control replies use `CapabilityResult.user_text`: the owner message plus its
  effect and recovery when needed, without private structured diagnostics
- capability and workflow result adapters retain effect receipts, recovery
  guidance, context attachments and snapshot references across wrapper boundaries
- diagnostic fields are redacted before JSON serialization. Already encoded
  diagnostics respect escaped quotes and newlines, preserving the cause after
  a credential while keeping the original host evidence separate
- complete output is validated before budgeting. Large output is saved as an
  immutable UTF-8 file with a bounded head/tail preview, local path and coverage.
  Static inspection instructions live in the shell/read tool descriptions,
  rather than every result. Business-query pagination is unchanged
- `search_tools()` lists visible owner domains. With domain alone it returns the
  complete compact directory, ordered by alias, with supplied filters preserved.
  Large directories use the ordinary output snapshot and `read_file`, not a
  separate directory cursor. Ranked searches retain their independent hit limit
- errors, status, retry decisions and recovery guidance do not consume the
  normal-output budget. Delivery does not summarize or truncate owner-authored
  errors, even when long; per-item receipts and recovery constraints stay intact.
  Owners keep stack traces in logs or explicit diagnostic snapshots. Execution's
  output validator captures its own rejected output at the validation boundary
- output-validation failures retain the provider's reported result and explicit
  effect receipt in `operation_result` and `effect_receipt` metadata, together
  with recovery guidance. These remain visible without reading the diagnostic
  snapshot and do not consume the normal-output budget; validation does not
  establish or reverse the provider's reported effects
- a completed operation may carry `delivery_error` metadata for a secondary
  output or guidance fault. This diagnostic is shown outside the normal-output
  budget without re-summarizing the owner's message; it does not change the operation's
  status or effect and does not authorize repeating completed side effects
- MCP `tools/call` and `prompts/get` use separate result envelopes. Prompt
  retrieval preserves messages and supplies a read receipt instead of applying
  a tool's `structuredContent` output contract
- Alias translation applies to Pal routing prose and internal schema annotations.
  Schema literals, defaults, examples, references and external MCP descriptions
  retain their original values for discovery, validation and invocation
- LLM schema presentation removes titles only at schema positions. Native
  reference expansion prunes root definitions only when local reachability is
  provable; scoped/unknown references retain their definitions. Validation keeps
  the original schemas. Presentation version 2 and compiled provider specs enter
  the generation fingerprint: deployment deliberately changes the tool prefix
  once, then deterministic compilation keeps it stable. Existing L1 tool-result
  text is replayed verbatim; discovery projection only affects new results.
- The internal path-deletion adapter (not a public model tool) removes the final filesystem entry. Symbolic links are unlinked
  without following their targets, including dangling links and directory links.
  SHA-256 checks apply only to regular files; snapshot guards check the entry
  being removed and continue to protect snapshot storage
- `read_file` preserves CRLF and CR between numbered lines and tells the model
  their JSON escapes. `edit_file` continues to match exact current bytes;
  callers remove display labels and preserve the delivered line endings
- full exception chains belong in redacted service logs or diagnostic snapshots.
  Owners use `exception_reason` at their error exit, and may use
  `render_diagnostic_record_for_llm` for health/lifecycle records. A failed
  diagnostic snapshot must still produce a brief error; it never authorizes
  dumping a traceback into a conversation. Successful business output retains
  its existing lossless storage-failure behavior
- tool-result delivery metadata is stored on the L1 `ToolResultIR`. A delivered
  read result remains verbatim in prompt history and owns its file grant until
  compaction retires that result. Snapshot files are owned by explicit L1 references, pending delivery and
  in-flight request pins; there is no elapsed-turn TTL
- Core commits L1 tool-result delivery and Execution file authority as one
  rollback boundary. If either side rejects a late or malformed delivery, the
  other side is rolled back and its uncommitted snapshot is retired
- Execution exposes one runtime-state port for logical input clocks, output
  references, file-read snapshots, and grants. Core alone coordinates whole-runtime
  snapshot/restore/reset. Native result-reference recovery validates the
  complete detached batch on the existing snapshot Ledger via the versioned
  restore contract. Installation repeats the storage-root and final-entry
  path guards before changing any ledger state. A successful preflight does
  not grant file access, and missing but correctly scoped references remain
  legal recovery records. The Python port only converts detached values;
  no per-reference filesystem validation runs in that native cold path
- instance-level actions are hydrated at runtime and compiled into exact bound
  actions

Lifecycle access is declared on each immutable tool execution contract: shared, exclusive, or owner-managed. Aliases never select locking behavior. The generic fence lives in Foundation; L3 providers are owned by Memory.

Resident and Bunshin turn execution use the same `ExecutionRuntimePort`, including
prompt visibility, result delivery and retirement. First-party implementations
upgrade together; consumers call declared methods without signature filtering or
optional-method fallbacks. The base runtime supplies the ordinary behavior, while
execution extensions override their owned session and evidence operations.

### Frozen model face and progressive exposure

Bootstrap captures the model-facing direct schemas/descriptions as an
immutable process value (`FrozenToolSurface`). The resident native profile
selects its C++ guard when `FROZEN_TOOL_SURFACE_ENABLED` is declared. Later
registry generations may add indirect routes or compatibly replace already
exposed direct routes, but a new or incompatible direct contract refuses before
publication. Withdrawals revoke actual call authority immediately; the frozen
schema does not itself grant permission. Scoped role/failure projections remain
explicit separate surfaces. `man_tool` is the model-facing exact-alias manual
entrypoint (formerly `read_tool`); the internal catalog read operation is
unchanged. The model sees no second compatibility tool schema.

Declared next-tool relations remain available to explicit manual inspection.
The ordinary model surface does not passively advertise them; after the first
successful committed L1 result, the result contains a small unbound signature
and use condition. Actual result-specific affordances retain their existing
validation and are not suppressed by this notebook. History compaction removes
success evidence with its corresponding retained records; no L1 query scan is
needed. Failure facts retain the explicitly authored public cause and typed
numeric process return code independently of ordinary successful-output
budget; private structured diagnostics never become public by inference.

### Native tool receipts

Physical language ABI 26 adds an optional invocation receipt after the
context tuple in the Portal reply. Rebuild the executable and the language
image together. The receipt is (kind, effect, retry). Complete results carry
no retry. Rejections require not_started. Failures carry their actual effect
and retry directive. Older unannotated plugin results have no receipt.
The converter never infers effect from text or arbitrary provider JSON.
The native execution result retains the receipt outside rendered output
and copies its effect to the existing ToolResult IR field for persistence.

Physical language ABI 27 adds an explicit registry inspection route to
the tool manifest. Only the regular execution provider registers it.
The owner validates the indirect binding and snapshots counts after the
native and provider surfaces merge. Discovery and snapshot builtins count
once in the direct surface. The role capability allowlist stays unchanged.
Rebuild and install the executable and language image together.

### Human consent on the resident tool facet

The Portal host compiles the authorization declarations into one immutable
table per tool generation. Only the pinned alias, canonical name and visibility
can receive its decision callback. A missing declaration or an unsupported
consent mode rejects the generation before publication. The callback rejects
changed declarations and failed provider policies. Resident-only routes
cannot request a Python policy or prompt that they would bypass.

The existing authorization policy runs first. A descriptor can additionally
require consent before dispatch (`consent="required"`) or ask after a
side-effect-free preparation (`consent="on_request"`). The latter gives a
trusted adapter one awaitable in `context["request_approval"]`. The adapter
must freeze the operation, present its full details, check for
`Decision.APPROVED` and revalidate before committing. Use required mode when
the host must enforce approval independently of the handler.

Execution pins the physical route at turn start. A single native permit
binds the generation, invocation, arguments, route and prompt to a deadline.
Approval image ABI 3 creates a prepared Jacquard permit at invocation
admission. A presenter may borrow exactly one pending card. Closing the
invocation retires an unused or outstanding permit. Cross-thread withdrawal
posts cancellation to the facet loop after invalidating the turn or
generation. Only that loop touches the permit and its presentation task.
The native approval image issues the random card ID, binds the displayed text
and operation with SHA-256, and checks both wall and monotonic deadlines at
settlement. The presentation timer only bounds the wait on the channel loop.
The channel presents a card and returns a decision. It cannot dispatch a tool.
A missing route, late reply or replaced presenter cannot grant access. First
enabling consent requires a cold start with turn destinations enabled.

### Physical delivery on ABI 71

The resident keeps the current Invoke and generation until the delivery
receipt arrives. Publishing a tool result consumes its batch ticket and
retains the exact rollback proof. The memory writer is released before
the plugin runs. Portal submits commit, abort and acknowledgement through
the facet worker, and the plugin loop posts a single completion to libuv.
A successful submission alone cannot advance the batch.

A refused commit rolls back the exact L1 write and triggers abort. After a
successful commit, a context or acknowledgement failure leaves publication
intact. The invocation reports the failure without repeating the tool.
Source-only blocking adapters for tests live in `tests/native_facet_calls.py`.

ABI 72 uses the same completion contract for registration release. Retired
callbacks leave the dispatch table before cleanup starts. Their provider
names stay reserved until cleanup succeeds. A failed stage with an acquired
closer returns an explicit rollback obligation to the host. A failed close
retains its cleanup obligation and refuses reattachment. At final shutdown
the host joins the facet thread once, after all admissions drain and the
loop runs the remaining aborts and closers in order.

The host owns the physical facet until quiescence. Each invocation keeps
its FF admission through libuv close. Each delivery callback and pending
delivery job holds its own generation pin and borrows the facet via Lease.
Create, copy, call and release callbacks on the owner loop. The worker
borrows only its queued job. Closing admission still allows an outstanding
result to settle. Drain completes after the last job closes and the last
callback releases its pin, including copies kept after the host retires.

### Facade failures and native receipts

Physical language ABI 74 imports `start_tool_invocation_v2`. Deploy the
resident, physical language image and Python facade together. The public
plugin registration API stays at version 2.

A failed lookup, decode, approval or handler call produces a three-field
fact (step, provider, detail). The Portal converter admits exact strings
and uses `bootstrap/tool_failure.hpp` to construct the full result. Unknown
steps, malformed facts and unexpected approval detail fail conversion.
A provider returning its own explicit receipt still uses the normal
result contract. A transform has exactly two fields.

| Failure | Effect | Retry |
| --- | --- | --- |
| Unknown tool or invalid arguments | not_started | correct_input |
| Provider veto or unsuccessful consent | not_started | do_not_retry |
| Handler exception or invalid return value | unknown | reconcile_first |

The native execution driver checks the receipt and JSON together. The
installed active-tools test exercises a veto, a missing presenter, a
throwing handler and a malformed return across the physical boundary.

### Built-in file delivery authority

The standalone Execution facade loads `_pal_execution_logical.so` at
registration. The embedded interpreter takes its library directory from
the mapped physical language image. Standalone Python uses the installed
CLI prefix. A missing or incompatible binding fails registration. The
role sandbox uses the existing read-only library mount.

One `FileAuthority` owns a C++ logical store for the active facet scope.
The facade resolves the active turn and sends typed evidence through
Portal. Repeated input IDs reuse the existing turn. Only committed
deliveries grant visibility. The store computes covered lines, inherited
ranges, source dependencies, fragment unions and snapshot expiry.
The GIL serializes short synchronous calls in the facet interpreter.
The store never retains a Python callback, calls file I/O or suspends.
Turn context lookup stays with the physical facade, so this adapter uses
the store's input reducer without a second turn-context map.

Version 3 admits reads, edits and writes through the existing FF file service.
The mounted handler prefers the registered async binding. Python retains
input validation, path resolution, snapshot pinning and presentation.
The facet loop submits a typed read and awaits its libuv descriptor on
Linux. On Darwin the loop schedules short timers because nested kqueues
can miss readiness. Cancellation drains the accepted read before releasing
its authority. A read consumes its ticket on terminal poll. An incomplete
delivery still grants no full overwrite rights.

For a mutation the workspace guard encloses the entire asynchronous call.
C++ observes the actual bytes, checks the revision and any existing visibility grant, builds
the edit plan and commits against the observed contents. If the role has
a mounted editor, only the protected host callback may perform the
replacement. Its intent must be claimed after Python receives the prepared
values. The store retains a separate physical receipt until presentation
finishes, including during cancellation or conversion failure. An applied
change must not be replayed. The Shell plugin has its own physical backend.

### Mounted local process action

The mounted `run_shell` action validates the local request and uses
`facet_process.run_local` to await a private native owner. Python presents
the resulting bytes, digests and exit information through the existing tool
contract. Cancelling an await drains the owner before propagating the
cancellation. The model receives a single tool result. The synchronous
file and shell declarations retain the action metadata and reject direct
execution. A missing private image fails binding. The legacy supervisor
remains available for comparison outside the mounted provider.

Exercise parity with `tests/test_native_facet_process.py` and mounted
delivery with `tests/test_native_execution_tools.py`. The separate Shell
plugin still owns its target selection and external workers.

### Physical facet publication

The language adapter claims the canonical runtime root before loading any
provider. A claim prevents another open or close of that root during
registration and teardown. The directory lock guards only the lookup and
publication here. Provider imports, registration and cleanup may call
other roots. Failed registration publishes no tools and drains acquired
closers in reverse order on the plugin loop before returning to the
loader. A host that already runs an event loop can use the same path.
This join applies only to unpublished rollback and final host teardown.
Mounted invocation, delivery and generation retirement keep their
asynchronous Portal replies.

### Direct provider replacement

The native Plugin Hub controls eligibility and lifecycle. Execution keeps
the four direct declarations stable, checks the actual registration and
settles calls against their owning generation. Explicit retirement can
restore the base group. Worker failure must never silently select a
different handler. See [installed switch checks](../../../docs/native_plugin_switch.md)
for the grant, busy probe, failure states and isolated test setup.
