# llm

Owns:
- `/think`, `/model`, `/refresh_llm_endpoint`, their button callbacks and presentation
- model-selection validation and endpoint-refresh effects; Core supplies context-change coordination
- shared semantic/native compaction execution, checkpoint prompts, schemas and validators
- one asynchronous semantic response stream for complete and streamed responses
- immutable provider-neutral LLM request, message, response, usage, and update IR
- ChatGPT plan OAuth registration, renewable credentials, and explicit usage-pause recovery
- explicit endpoint selection; no automatic fallback or implicit first endpoint
- independent native shape images, model assembly/access images and common
  strategy images over generic HTTP/SSE and persistent WebSocket transport
- an independent Python portable model implementation for differential tests
  and explicitly selected non-native profiles
- immutable endpoint compositions built from validated LLM configuration
- endpoint-declared thinking enums and per-endpoint selection
- exact-model policy, response hooks and access semantics bound by the
  selected native assembly; Python hook directories are portable-only
- DeepSeek-only recovery of leaked DSML body envelopes before Core, L1, or
  Channel can observe executable tool calls
- provider-neutral, resident-process usage accounting
- endpoint retry, timeout, preflight, and usage accounting reused by
  ordinary and compaction requests

Projection sessions are process-local derived state. Recovery restores L1,
including native replay envelopes, then rebuilds the projection.

The internal `LLM_SETTINGS` port includes ordered coherent snapshots and
atomic fixed-key patches. Model-host ABI 147 introduced the snapshot
contract (`MODEL_SETTINGS_SNAPSHOT_ENABLED=1`); ABI 148 also owns the
closed cache configuration command. The settings owner owns both the transaction and its
actual before/after observations on the existing native FF storage lane.
An unsuccessful write or readback returns a typed storage/cleanup extent,
never fabricated values from the proposed patch. Native composition
requires the contract at startup and explicitly refuses an independent
snapshot nested inside a staged compatibility transaction. The portable
repository implements the same value contract. The shared native cache
configuration operation owns its four fixed keys, validation and
before/after projection; other plugin-private key interpretation remains
with the corresponding domain owners.

The independent human side-question path uses the distinct
`GenerationPurpose::side_question` (Host ABI 147 / image ABI 95).
It retains a disjoint logical scope, has no tool surface or history
publication authority, and never remembers its response as an ordinary
conversation continuation parent. Semantic Compact carries its existing
separate purpose. The selected image remains responsible for provider
continuation and transport policy. The native model ledger includes a
monotonic snapshot revision (Host ABI 147); overlapping receipt consumers
retain the newest observed accounting rather than replacing it with an
older snapshot.

Provider item commitment receipts now live in the typed Message owner
record (IR SONAME 33, Model Host SONAME 150, image ABI 96).
The cold converter and response export preserve the existing
`committed_items` envelope, including absent versus explicit empty
inventory. Old noncanonical values are preserved without granting
typed settlement authority. Shape request projection and token counting
do not admit, serialize, or validate this local receipt as a wire field.
The actual response recovery policy and legacy unsigned-draft repair
consume typed local evidence. Rebuild all matching dynamic images.

The remaining private-recovery marker is now a typed strategy fact
(`RecoveryReplay`, IR SONAME 34 / Model Host SONAME 151 / image ABI 97).
The protocol adaptation receipt belongs to the response owner.
Legacy spelling stays at the record converter; a malformed recovery
fact is never interpreted as a valid private replay. Shape validation
no longer counts or whitelists generic Metadata fields: actual roles,
parts, scoped instructions, authored-context identity and exact replay
binding are still checked. The model metadata projection has constant
empty visibility; the explicit legacy all-record envelope preserves
local fields. All dynamic images must match the updated layout.

Historical context identity now belongs to the sparse typed
`MessageOwnerRecord::context` (IR SONAME 35 / Model Host SONAME 152 /
image ABI 98). The old seven annotation keys retain their exact values at
the durable record converter. History selects visible context and cache
scope using typed facts. Detached semantic copies retain only necessary
derived facts, not the original context record. Generic owner annotations
on ordinary user messages cannot cause model admission failure. Context
provenance and actual replay/semantic validity remain distinct concerns;
the source identity does not grant tool authority.

The context record also owns actual Prompt-context revision, withdrawal,
title/action, event identity and Checklist active/list/count facts
(IR SONAME 36 / Model Host SONAME 153 / image ABI 99). Numeric revision
and count use uint64, Checklist remaining uses a typed string vector.
The old JSON spellings are durable record compatibility, not History
business queries. Coincidentally named extension keys on other message
kinds remain opaque, and do not participate in Checklist restoration.

Strict native model metadata derives instruction support and effort
transition facts from the selected assembly's existing immutable binding
policy, not a second model-name/URL preset table in Python. The facade
maps the effective codec flags to the public metadata fields; the
portable profile retains its independent reference implementation.

The strict native resident reads its enabled endpoint catalogue on the
existing native model SQLite owner lane. The typed column contract is
`endpoint_catalog_fields.def`; SQL selection, row decoding and Portal
conversion use that same schema. Cold JSON extension values retain their
original precision at the DTO boundary, and the existing validated
`LLMEndpointSpec` contract is still enforced. The resident resolver
receives sealed immutable snapshots, not Peewee model objects. The native
owner returns exact ordered row revision receipts; unchanged acknowledged
rows do not retransmit JSON or reconstruct their sealed DTOs. The bounded
raw revision cache retains at most the current catalogue inventory; a
refresh prepares the entire candidate before publication. CLI/provisioning
edits continue to use the existing administrative database contract.

Passive LLM inspection reads one committed catalogue receipt from the
model owner lane (`MODEL_CATALOGUE_VIEW_ENABLED=2`).
It supplies the exact generation, selected/effective identity and ordered
public endpoint display values. The native inventory includes only the
fields needed by inspection/list/status, not URLs, credential references
or request capabilities. A pending publication, stale generation or
incomplete presentation is an explicit refusal. The Python presentation
facade decodes that receipt without joining endpoint resolver DTOs.
Status reads do not refresh settings, activate endpoints, or perform
provider I/O.

Model-host ABI 125 also freezes the declared cache policy when preparing
a catalogue generation (`MODEL_CATALOGUE_CACHE_SNAPSHOT_ENABLED=1`).
The owner publishes the complete snapshot only with the catalogue
commit. Native turn-settings capture returns that same snapshot with
its effort receipt; no repeated Python cache-policy selection or second
native read is needed. Direct read-only cache snapshots remain available
during pending model selection since selection cannot change a committed
catalogue. The portable model-hook precedence remains confined to the
portable profile. Actual cache semantics and provider-specific strategy
are unchanged and still belong to the selected model assembly/shape.

Model-host SONAME 155 requires the committed reminder-read contract
(`MODEL_CATALOGUE_REMINDER_ENABLED=1`). The actual Native LLM facade
reads one Model FF-lane receipt combining the committed selected endpoint,
the admitted assembly's resolved cache mode and its bounded observation
book. It no longer asks Python to select the endpoint, materialize the
catalogue inventory, or resolve cache mode on each reminder inspection.
The transitional catalogue converter supplies the existing process-local
observer binding identity at cold compilation; the independent C++ cold
compiler derives its binding from the persisted endpoint declaration.
No provider operation or paid cache authority can be produced by this
read. Pending selection/catalogue publication and stale generations refuse
explicitly. Independent ordinary human generation now captures reminder
observations on the same Model lane: the actual joined-success receipt
and reported usage settle the book; absent usage retains the physical
shape estimate or already measured native preflight estimate. The
selected generation's attached assembly supplies the lifetime descriptor
without reopening an image pathname. Descriptor memoization is local to
that exact image generation. Side questions, failed responses and
semantic/opaque Compact do not replace the ordinary reminder observation.
The transitional invocation adapter still supplies its existing
observations; plugin-owned timer/card and paid renewal behavior remain
separate.

Model-host ABI 128 captures the bound model's public instruction,
effort and complete endpoint presentation facts with the same committed
catalogue generation (`MODEL_CATALOGUE_METADATA_ENABLED=3`). The frozen
metadata receipt retains the public replay binding order while requiring
its set to equal the existing admitted replay policy. Actual replay and
generation guards are unchanged. The typed presentation fields are
checked at candidate publication; configured display limits retain
exact decimal spelling and open capability JSON remains opaque and
lossless. Public metadata reads do not call the model strategy,
recalculate replay compatibility or join a mutable Python resolver DTO.
The Python adapter decodes the detached presentation document only.
Explicit low-level catalogue fixtures without the full presentation
declaration cannot produce a complete public metadata receipt.

The strict resident also binds the native usage ledger on the existing
model FF lane. Successful logical requests, separate provider attempts,
failed requests and keepalive attempts contribute typed accounting
facts. The owner deduplicates attempt identities and publishes endpoint
and total aggregates together; reported-field completeness and latest
usage are preserved, including explicitly unknown cost/cache counters.
The Python adapter retains neither a second aggregate nor an RLock.
The existing DTO/status surface remains unchanged. This does not
change how requests are submitted or retried.

Responses diagnostics record provider-reported `input_transformations` at
attempt settlement, including native compact and keepalive as separate
operations. The `llm_input_transformations` service-log event contains item
IDs, actions, types and reasons, never reasoning content. A null field means
the provider did not report the diagnostic; an empty array is distinct.
Output reasoning IDs and the local first-difference comparison allow removed
items to be traced to their originating responses, even after L1 compacts.
These observations never alter replay or prompt-cache planning.

Does not own:
- durable conversation state (endpoint configuration and protected OAuth sessions are LLM-owned)
- durable token, cache, or cost history
- local side effects
- tasking state
- scheduler state

Exposes:
- `LLMRequestIR`, `LLMMessageIR`, `LLMResponseIR`, and shape codecs
- `EndpointResolver`
- `LLMRuntime`
- `pal llm list`, `pal llm add`, and `pal llm delete` for endpoint administration without direct
  database edits. An installed standalone Native artifact owns the public
  list and delete operations through the cold CLI handoff. Native deletion
  requires the offline runtime lease, removes only the exact endpoint and
  associated settings, and retains shared credential material. A failed
  Native deletion never retries through the legacy repository.
- The explicit Native catalogue commands `pal llm add --declaration <row.json>`
  and `pal llm update <endpoint-id> --display-name ...` (also notes and
  priority) execute the existing C++ offline insert and presentation
  transactions through the public CLI. The complete declaration format
  is documented in the Native bootstrap guide. Neither operation
  provisions credentials nor rewrites an existing endpoint's wire
  declaration. The explicit insertion's optional `--set-active` writes
  the initial active setting atomically with the new enabled endpoint,
  only for an unselected runtime without a checkpoint or role store.
  Existing sessions use the ordinary human model selection flow. Duplicate or unsupported arguments, unavailable runtime
  lease, or missing executable are refusals. The historical flag-based
  add/replace wizard remains a separate not-yet-cut-over operation.
  Its read-only Native prerequisite, `pal llm check-replacement
  --declaration <row.json>`, compares actual Model SO route facts and
  the authenticated resident and role History dependencies and passive
  offline role-store quiescence. It never applies a replacement.
  `pal llm replace --declaration <row.json>` repeats the check and commits
  one exact existing declaration under the offline Native owner. The
  mutation preserves active/effort settings and credential material.
  For an unbound row, both commands also accept `--first-binding <file>`
  instead of a complete declaration. The file contains only `endpoint_id`,
  `wire_shape` and `native_model`. The native owner reads the other fields
  under the offline lease and applies the same history checks.
  A changed wire route with an unverified role runtime is refused; a
  compatible, stopped role store (or proven absence) must be protected
  by the existing lifecycle exclusion until the commit settles.
- `/status` for active-model, request, token, cache-hit, reasoning-token, and
  provider-reported cost statistics
- semantic compaction consumes the same generation stream; bound native strategies use the same endpoint
  auth/transport lifecycle for standalone compact and exact input-token counting
- model adapters bind request hooks, response normalizers and compaction policy;
  see [model compaction](../../../docs/llm_compaction.md)

Invariants:
- a persisted endpoint is uniquely identified by its lowercase access-provider slug and exact upstream model ID; `endpoint_id` is derived as `{provider}-{model_id}`. Display labels and wire shapes are not identity.
- provider is credential/display/telemetry identity and may select only a
  response-syntax normalizer; it never selects request semantics or a codec
- discovered catalog suggestions (`context_length`, `supports_thinking`,
  `supports_tools`, `supports_vision`) remain durable administrative metadata;
  the validated top-level endpoint fields own these constraints. Request
  capabilities omit those catalog keys, never unknown wire extensions.
- the validated endpoint row is the only thinking-level truth source
- Resident thinking requests are frozen at turn admission. The first turn in
  a prefix pins its root effort in L1; documented/verified effort-update
  routes append a native update before the next user message. Other routes
  retain their root until a committed compact (not promotion or expiration).
  Tool rounds, retries, and keepalive never choose a new effort. Native
  standalone compact omits update items from its submitted copy and restores
  the captured effective effort alongside the returned window.
- non-off effort values are transmitted unchanged in each shape's wire field;
  there is no effort mapping table or codec fallback to another level
- configuration errors list shape-accepted levels; invalid defaults and runtime
  selections list the endpoint's declared choices
- `lowest_supported` resolves after endpoint selection, clears inherited manual
  thinking budgets, and leaves the ordinary conversation's selection unchanged
- endpoint-declared unsupported request parameters are omitted by codecs while
  the provider-neutral generation policy remains unchanged
- request contexts bind exact-model sampling defaults for native and `openai/`
  model IDs, independently of provider or transport. Explicit `sampling_policy`
  overrides the default; projected requests share the final parameter guard
- exact-model hooks can modify only messages and tool definitions
- codecs classify reasoning, body text and native tool items before any
  provider-specific normalization; reasoning and body examples are not tool calls
- codecs split native envelopes into non-executable response blocks, retaining
  tool input as raw JSON/string values until protocol adaptation is complete
- the built-in DeepSeek Messages binding declares its independently loaded
  native model assembly. Ordinary generation and multi-round semantic
  replay use its native response hook, rather than invoking the Python
  normalizer. A custom provider or endpoint override needs its own native
  contract; it is never silently replaced with a built-in equivalent.
- endpoint assembly binds provider defaults followed by exact-endpoint hooks;
  the common response decoder runs after both layers and alone creates ToolCallIR
- Runtime consumes the semantic `LLMEndpointInvokerPort`; lifecycle, projection
  receipts and attempt accounting use `ManagedEndpointInvokerPort`, independent
  of the concrete invoker. Custom semantic invokers return already-adapted IR;
  Runtime never converts their output back to blocks or re-runs protocol hooks
- endpoint cache capabilities bind before policy execution. Explicit
  `prompt_cache.protocol` overrides compatibility presets; unknown endpoints
  use `general`. Cache planning consumes bound capabilities rather than
  inferring them from provider identity, URL or model names
- built-in DSML recovery is exclusive to the DeepSeek provider hook; it never
  runs on other provider identities or inside reasoning
- the DeepSeek decorator streams ordinary text and examples but retains possible
  top-level DSML tool envelope prefixes across chunks, outside Markdown examples
- only successful terminal DeepSeek responses can promote complete DSML to a
  tool call; native structured calls retain precedence and provider call IDs
- SDK clients are reused per endpoint and retired safely when the active endpoint changes
- `wire_shape`, `auth_kind`/access profile and `transport` are independent node
  configuration. Load/refresh compiles an `LLMEndpoint` with a fixed codec,
  authentication provider, transport and both response-hook layers. Requests execute that composition;
  access profile never chooses HTTP versus WebSocket. Replaced compositions
  reject new admission and close after their in-flight requests finish.
- `http_transport` owns SDK clients and request/response lifetimes;
  `websocket_transport` owns persistent Responses sockets. Sequential socket
  requests can reference accepted output on the same socket using `previous_response_id`.
  Native Gemini Interactions uses `previous_interaction_id` over HTTP. Both paths
  retain full local replay and verify the exact input prefix for each logical scope
  and endpoint generation. Set `continuation_mode=full` to force full replay and
  disable Gemini interaction storage. Cache diagnostics record the provider's cached
  input tokens separately from the transmitted byte count and first-frame latency.
  Semantic compaction may continue a matching frozen left prefix on its source model.
  Following a model switch, the destination starts with the committed checkpoint.
  Concurrent WebSocket requests hold
  exclusive sockets. Cancellation, uncertain writes, failed responses, token
  rotation and endpoint changes retire affected sockets through fd leases.
  Shared request, cancellation and transport-error types live in
  `transport_contracts`; `transport` preserves their existing import entry points.
- WebSocket never automatically replays an ambiguous write or interrupted
  response; a fresh connection is prepared for a subsequent request instead
- API credentials are endpoint-local; requests retry only the selected endpoint
- ChatGPT plan credentials may be shared by endpoints; subscription requests never
  fall back automatically, and a usage pause requires explicit user recovery
- provider-confirmed item boundaries commit immutable response items into IR;
  open tool drafts are never executable, while a committed tool item survives
  a later length terminal and is executed once through Core's normal tool effect
  path after the response iterator closes
- streaming and single-shot responses pass through the same codec-owned JSON-frame iterator
- failed provider attempts retain bounded private response frames, exception
  chains and the owner's pre-submission R snapshot, when available; successful
  attempts and cancellation do not write failure captures
- LLM failure replies contain the public cause and applicable recovery guidance.
  Raw exception text, provider error envelopes and attempt metadata stay private;
  known error-envelope text never streams as assistant output
- decoder state and provider stream events remain private to LLM; only validated
  response IR crosses into Core, L1 and Channel
- closed L1 turns preserve reasoning parts and replay envelopes until explicit compaction
- transport admission and accepted output are separate owner-side lifecycle events
- L1 is the replay authority; frozen projections can be rebuilt without native loss
- projection send receipts contain no response payload. Native projection
  material derives from the accepted message's replay, never from independent
  pre-hook capture; tool ids, names and arguments must agree with accepted IR

The [LLM contract](../../../docs/pal_llm_contract.md#thinking-selection-validation-and-wire-encoding)
defines accepted configuration vocabulary, per-shape `off` behavior, manual
budget validation, and configuration/restart boundaries. LLM owns compact's
visible summary limit and total output allowance; see the
[compact contract](../../../docs/pal_memory_contract.md#compact).

Model-facing inspection uses one indirect `inspect_llm()` call without arguments.
It returns all loaded enabled endpoint capabilities with `(active)` on the selected
label, current thinking and process usage summaries. Configuration and human
status controls keep their existing ownership; see the LLM contract for accounting
scope, unavailable-state handling and activation boundaries.

`snapshot_turn_settings()` returns an immutable `LLMTurnSettings` for the current
thinking choices and cache policies. Core and Bunshin consume the same snapshot;
refresh errors propagate instead of silently selecting empty settings.
`resolve_output_budget()` owns endpoint limits and the configured default,
including a caller's explicit requested budget.

Preflight resolves the selected endpoint once after refreshing settings. On an
admitted native route the model lane measures the request and applies a static
FF budget policy in one dispatch. Its receipt either settles the local budget
or carries the exact terms for a provider count. The async caller observes
Count on the existing native poll descriptor. Each planned Count carries its
own pricing and budget terms to the model lane. A cached or streamed success
returns the final budget decision in the same receipt. Ordinary token-count
callers still receive the input token count. Cancellation joins the outstanding
observation before closing its lease. An SDK endpoint with a synchronous counter
uses a worker. Endpoint hooks and the public advice object remain Python-owned.

Cache keep-alive retains one process-local resident wire request after a
successful explicit-cache generation. The bound codec constructs an isolated
bounded-output request without changing effort or marker positions. Provider
usage renews the matching reminder epoch only on a complete read with no
writes and no reported reasoning removals. Responses heartbeats preserve the
original top-level `instructions` verbatim, even on suffix-capable models, and
append one unmarked user PING after the original input. A provider may treat
`instructions` changes as a distinct reasoning context even if prompt-cache
tokens are shared. Keepalive attempts never advance response lineage, change history, or
contribute to the normal cache ratio. The scheduler remains plugin-owned.

## Endpoint identity cutover

New configurations use `pal llm add --provider PROVIDER --model-id MODEL`.
`--replace` updates that pair. ChatGPT OAuth uses provider `chatgpt`, not
`openai`; upstream namespaces such as `openai/gpt-6.2-sol` remain intact.

For legacy databases, first run `pal llm migrate-ids --dry-run --runtime-root ROOT`.
Each duplicate requires `--keep OLD_ID`; the chosen route's settings win.
The same repeatable `--keep OLD_ID` flag works with `pal setup --upgrade`.
Run the same command without `--dry-run` only after the external host and all
Bunshin workers have stopped. It backs up changed databases and configuration,
updates references, and keeps resident and role recovery journals unchanged.
Interrupted migrations block startup and restore the backup on offline retry.
A pure rename retains verified native replay aliases but starts a new local
cache identity. Incompatible route changes require a source semantic handoff.


### Native model service (ABI 77)

A complete native resident selects required direct native model execution.
Resident model controls use the native command table. The historical
Python command parser, panel renderer, control handlers and host registration
live in tests/legacy_host/llm_*.py. The package retains passive inspection
and no longer exports pal.llm.register_with_core.

In the mixed-host test composition the Python adapter supplies endpoint
identity, semantic IR and owner pins, and observes typed settlement receipts. It does not run a
provider SDK, shape encoder, response hook, credential resolver, cache
strategy, independent retry loop, or compatibility worker for that route.
Unsupported capabilities and missing images fail explicitly before submission;
an admitted operation failure never changes engine or endpoint.

Each model requester composes an exact URL/model identity with independently
loaded shape, model assembly (access, model strategy and hooks), and common
strategy images. The stable host owns type-erased Portal contracts, FF
operation lanes, generation pinning and generic transport. All models share
the same semantic interface. Compatible image changes can refresh without
rebuilding the resident; a replay-contract change requires explicit source
handoff and compaction. The image identity must be new rather than replacing
a loaded binary in place. See [the native model contract](../../../experiments/native_core/model/README.md)
and [migration acceptance](../../../docs/native_model_service_migration.md).

Native L/R and immutable tool pins provide exact generation and auxiliary
projections. The owner retains accepted wire, marker cuts, provider read
evidence and economic carrier permits; it reuses frozen L without Python
materialization, distinguishes local retention from provider cache lifetime,
and supplies compact sources without rereading the body. Count, recovery,
keepalive, checkpoint proposal, successor validation and retry use the same
generation-affine native service. Memory alone commits durable L replacement.
Bunshin remains a separate process: its Manager admits semantic RPC through
the native service, not a parallel SDK or provider-frame gateway.

Earlier pilot flags and portable implementation remain explicit development
and independent differential profiles; they are not fallbacks for the
complete native resident. The remainder of this README describes both the
shared observable contract and the portable oracle; SDK and Python-hook
implementation details apply only to the latter.

### Default Native model data admission

The Native bootstrap binds the exact ModelHost constructor and persisted
settings, effort, selection, endpoint catalogue, public catalogue metadata
and usage ABI declarations before memory storage reconciliation. The
default profile requires the already-declared complete model service and
these data contracts; missing versions no longer select the Python data
repositories. Explicit experimental pilots retain their declared selection.
Actual model-host construction consumes that bound contract and checks
required data methods before model settings or catalogue configuration
transactions. A method refusal joins the newly constructed lane and
reports any cleanup failure. The same host supplies the native settings,
endpoint and usage adapters. No access protocol, provider shape,
transport, model strategy or request admission semantics change here.
