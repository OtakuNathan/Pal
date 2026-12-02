# Current Implementation Notes

This is a current-code sync point, reviewed on 2026-10-29. It describes source
behavior, not the enabled or loaded state of a particular installation. See the
[runtime map](pal_runtime_stack.md) for ownership and the
[documentation index](README.md) for user guides, contracts and historical evidence.

`/btw <question>` is a temporary, read-only-by-instruction side turn using a
snapshot of L, the resident cache identity, and independent execution/projection
state. It does not append to resident conversation history. See
[Temporary side questions](btw_side_questions.md) for lifecycle and activation.

## Domain communication contracts

Domain-owned protocols describe service calls; `PortKey[T]` identifies them at
assembly without erasing their type. `PortRegistry` validates declared methods
and call signatures before publication. A rejected candidate cannot replace a
published service. Consumers subscribe once with `PortRegistry.observe(key)`.
Publication pushes the new owner into `ServiceRef.current`; reads do not look up
the registry or compare generations. An operation retains its captured owner until it ends.

Required capabilities must be declared, not inferred by callers using
`getattr`, signature inspection or retrying a different signature after
`TypeError`. Optional capabilities have explicit optional ports. Reflection
for module admission, SDK boundaries and incomplete diagnostic snapshots
remains isolated at those boundaries.

`mypy-contracts.ini` lists the migrated type-checking surface. The dynamic-access
inventory prevents new probes while remaining domains are migrated; each
domain change removes retired entries rather than replenishing that baseline.

## Prompt Assembly

Instruction layers are separate:

```text
System: Identity -> System Map -> Source of Truth -> Prompt Context Policy -> Operating Rules -> Priority -> Tool Policy -> Mutation Policy
Developer: Persona -> optional role System Map -> Operating Guidance -> Task Flow -> Tool Routing -> Tool Efficiency -> Memory Guide -> Skill Guide -> Knowledge Storage Boundary -> Requirements -> Task Acceptance -> Output Contract
Context: continuity/L1 messages and resolved artifact references, followed by current-input runtime reminders
```

The compiler omits blocks that have no registered fragment for the current
runtime or role. Fragment section names are a closed protocol: an unknown
section fails prompt construction instead of silently dropping instructions.

Ownership:

- Identity comes from the identity provider.
- System Map, Source of Truth, Prompt Context Policy, Operating Rules, Priority, Tool Routing, Tool Efficiency, Mutation Policy, and Knowledge Storage Boundary come from core prompt fragments.
- Task Flow comes from the checklist provider. The behavior advisor and its
  resident guidance blocks are retired; emotion renderers contribute to the hub.
- Memory Guide and memory context projection come from memory providers.
- Skill Guide comes from skill providers.
- Role runtimes such as Bunshin may add Requirements, Task Acceptance, and
  Output Contract fragments. Output Contract owns terminal response and
  structured-submission instructions; it is not ordinary chat guidance.

Prompt context blocks are XML-style tags. Current dynamic user-context tags include:

- `<conversation_summary>`

Scheduled Proactive work runs in an independent Bunshin workflow. Its model-neutral result is appended to the resident L1 tail on the next ordinary user turn.
Skill manual injection is rendered as reference material inside a `<system-reminder>` tool result rather than as a separate dynamic user-context tag.

Identity and preferences are read from the resident identity service projection.
`pal identity refresh` updates refreshable fields after an authorized durable edit;
the resident model preamble (including persona and preferences) remains pinned
until a committed compact epoch. Prompt contributors supply candidate values;
warm resident requests reuse the frozen preamble and compile dynamic context.

## Memory Projection

Resident conversation recovery now uses the existing encrypted baseline plus
incremental journal records at L admission and round closure. Full L1 remains a
RAM-owned working set; its durable copy preserves reasoning, native protocol,
closed R and output references. Restored active turns become interrupted context,
never automatically replayed execution. Bunshin keeps its existing role recovery.

Resident persistence is centralized in `pal.memory.persistence`. Round/L-admission
boundaries save encrypted working recovery. Compact and reset archive only dialogue
removed from the working set as credential-redacted UTF-8 JSONL, partitioned by
message date in Pal's configured timezone under
`data/conversation-history/YYYY-MM-DD.jsonl`; unknown legacy clocks use `undated.jsonl`.
Startup, normal shutdown and midnight do not archive current working dialogue.
Compact adds daily file paths, archive operation, conversation ID and message/time
coverage to continuity. Reset preserves prior history and archives the removed work.
The lookup affordance explains `rg`, `jq` and per-message conversation/message IDs;
appended corrections use the latest version of that pair within a daily file.
Legacy current/compact files migrate at an archive boundary, with interrupted
migrations preserving their sources for reconciliation. Startup does not migrate
them. The text projection retains dialogue and initial tool previews, without reasoning or external
snapshot ownership. Historical wording, recorded actions, maintained memory and
current runtime state have distinct evidence boundaries.

The current memory prompt no longer exposes one generic `Working Memory` block.

Current memory-context blocks:

- `Recent Context`
- `<conversation_summary>`

Recalled memories retain `mem_ref` for `update_memory` and `forget_memory`.
Copy the exact reference, including its fact:/case: prefix; it is not memory content
and should not be copied into a newly remembered body.

Recalled bodies reach the model only through recall tool results and their output snapshots.
L2 entries are not injected again on subsequent rounds or turns. This applies to
Pal and Bunshin; the continuity summary remains on the existing compact/L1 path.
The behavior advisor has been removed; manuals remain on-demand skills.

## Artifacts

Current-turn artifacts are driven by `event.payload["artifact_refs"]`.

Rules:

- Explicit current artifact refs are authoritative.
- Empty current text with no current artifact refs does not expose historical hot artifacts.
- Historical hot artifact fallback requires explicit artifact/file/image/audio language.
- Weak deictic references such as "this" or "that" do not trigger historical hot artifact exposure.
- URL text is ignored when checking historical artifact relevance.
- LLM-visible artifact metadata hides source secrets.
- `local_file.preferred_path` may be shown only as safe metadata for tools that explicitly accept local paths.

## Tool Surface

The LLM tool window exposes `DIRECT` descriptors and explicit
`metadata.native_function=True` opt-ins. Other `INDIRECT` tools are discovered
through `search_tools` and invoked through `call_tool`, using `man_tool` only for
missing contract information. There is no tool-surface configuration or general
refresh command. Plugin lifecycle changes publish registry generations; resident
implementation changes require a host restart. Missing optional next-tool hints
are omitted from model descriptions until their targets become available.

Use `read_file`, `edit_file` and `write_file` for ordinary UTF-8 reads and edits.
Use `run_shell` for commands, tests, builds, scripts and repository text search;
prefer `rg` for search and `rg --files` for file enumeration. Runtime/module
diagnosis uses the appropriate inspection tool or supported maintenance CLI.

MCP-projected tools and prompt render capabilities are not resident by default.

## Control And Channel

Registered slash commands are runtime-private control ingress. When `/...` text matches a registered control command or alias, it does not enter the LLM prompt, does not become conversational input, and does not write the raw command text into L1. The control plane parses matched commands deterministically into `ControlAction` values.

Slash-like text that does not match any registered command falls back to the ordinary `user.message` path. This lets users write normal messages that begin with `/` without being stopped by an unknown-command response. If the command name matches but the arguments are invalid, the registered command still returns a control error.

Telegram command text may arrive with a bot mention suffix, such as `/control@PalDevBot`. The command normalizer strips the leading slash and the optional `@BotName` suffix before lookup, so `/control`, `/control@PalDevBot`, and `/refresh_llm_endpoint@PalDevBot` resolve to the same registered commands.

`/refresh_llm_endpoint` is a built-in control command. It bypasses LLM reasoning and asks PalCore to refresh LLM endpoint topology from the local database for future turns. It is exposed in:

- the `/control` textual command list
- the Telegram command catalog
- the inline control panel as the `Refresh LLM` button

The inline button uses the generic `control.command.run` interaction action, which dispatches the same command handler as the slash command. Refreshing LLM endpoints changes routing for future turns only; it is not a mid-turn model switch.

Channel endpoints render platform-specific control UX. Telegram owns command menu publication, inline keyboard rendering, callback token mapping, and message editing. PalCore and Control receive typed interaction results, not Telegram callback payloads.

Channel providers are managed through `ChannelEndpointProviderManager`. The recovery socket is resident; detachable providers are discovered by PluginHost.
New plugins use `<runtime_root>/plugins/community/<plugin_id>/plugin.toml`, declare
`[channel] endpoint_types`, and return `ModuleHandle.channel_extension` from
`start(scope)`. Legacy `<runtime_root>/channel/providers/<provider_id>/provider.toml`
and `build_channel_provider(context)` remain supported in place.
The manager exposes unified provider routing, endpoint inspection, auth/backlog/health
and endpoint lifecycle; PluginHost owns metadata discovery and code generations.

The important boundary is:

- manager owns registration, hub topology, endpoint-to-provider routing, and LLM/core-facing capability entrypoints
- provider owns endpoint lifecycle, attach/detach mechanics, platform SDK usage, provider-specific introspection, interaction rendering, and interaction result normalization
- `channel_kind` remains the endpoint row discriminator for persistence and deserialization; core should not infer platform behavior from it

Channel provider code is owned by PluginHost generations; ChannelRuntime and endpoint hubs remain resident. Native plugins return `ModuleHandle.channel_extension` and declare `[channel] endpoint_types`; legacy `provider.toml` packages are adapted in place. `rescan_plugins` discovers metadata, `manage_plugin(operation="attach")` loads providers, and `manage_plugin(operation="reload")` replaces code and restores eligible transports. Disabling or detaching preserves hubs; physical removal transfers backlog to the recovery socket. Endpoint detach keeps the owning plugin loaded. `manage_channel_endpoint(operation="restart")` refreshes one transport without reloading code. Cleanup failures retain generation ownership for retry.

Automatic compaction failure is a terminal result for the current turn, not a Safe Mode trigger. Pal preserves memory/tool RPC state, reports the failure directly, and asks the user to run `/compact` manually and resend the request.

Interaction is typed internally but realized per provider. Telegram may use inline keyboards, callback queries, command menu publication, message edit, reaction, and typing. Socket/CLI/Web providers may choose their own transport shape. Core and Control consume typed actions/results only.

Silent tasks can select the built-in `null` endpoint, which discards output without
transport I/O or replay. JSON null clears a proactive destination; the string
`"null"` selects the sink. Socket buffers/ACK/replay make it a communication
endpoint, not a discard destination.

## MCP

MCP is a first-party detachable plugin backed by a manager sidecar.

The sidecar owns:

- config discovery under `runtime_root/plugins/mcp`
- stdio process/session lifecycle
- initialize and `notifications/initialized`
- tools/prompts pagination
- tool calls and prompt rendering
- discovery snapshots

The Pal plugin owns:

- starting/stopping the sidecar
- refreshing projection
- publishing compiled capabilities
- registering declared MCP prompt skills

Current defaults:

- MCP server request timeout: 300 seconds
- Pal-to-manager IPC timeout: 300 seconds

## Bunshin

Bunshin is a detachable first-party plugin backed by a manager sidecar. PalCore
sees only the sidecar port, an event source, and control handlers; the manager
owns Task/workflow persistence, graph execution, role leases, and process-shell
lifecycle. A Task has one current workflow, addressed publicly by Task name;
workflow and aggregate identifiers remain manager-owned.

In planned mode, the Architect receives the original requirements and family-specialized
`architect.yaml` template, designs the graph and module contracts, then writes
the family-defined graph document. The manager validates and compiles that
document to GraphIR. Executors and checkers consume their bound module view,
contract, checklist, and Git baseline; `task.yaml` is only their final fallback
source. A role is a logical coroutine backed by a short-lived process shell;
its serialized runtime state is the resume boundary. Independent ready graph
nodes may run concurrently under the manager semaphore, while each node keeps
its own worker/checker pair and worktree.

For an already settled software repository task, [direct mode](bunshin_direct_mode.md)
uses one repository node with Coder/Verifier, skipping Architect and architecture
review while keeping durable task state, isolated workspaces and publication checks.
Historical failed runs do not describe current Bunshin readiness.

Manager task notifications are durable outbox rows. The Pal-side provider
buffers them and drains them through the Core event loop. The event remains
in-flight until Core reports that the concrete channel endpoint accepted the
reply/interaction/attachment into its provider queue; only then is the manager
row ACKed. Provider failure releases the reservation and defers the same row.
The current Task delivery binding is manager-owned and can be rebound by Task
name; the public result reports only Task, destination channel, and `changed`.
If the current endpoint is unavailable, the manager may use the live socket
recovery route. No channel receipt or remote business response is required for
the ACK boundary.

Compaction uses the shared agent kernel and one continuity schema, prompt,
validator and full renderer. Host adapters retain task-source semantics, clocks
and memory-candidate policy. It operates on frozen LEFT and commits atomically;
pending RIGHT, closed tool protocol and external module views retain their
authority. A reset likewise waits for the active logical turn to exit. A bounded timeout reports that reset was not
applied and preserves the active turn rather than clearing live state.

Bunshin capabilities use the current V2 Task/workflow surface and scoped role
tools. Legacy work-order/plan-builder/artifact-report APIs are historical and
must not be inferred from this document. Sandbox policy and capability policy
remain independent: the process shell is constrained by bwrap where available,
while the role's published capability registry enforces what the LLM can call.

## Capability Boundary

Capability availability is runtime state.

Persisted metadata may explain prior state, but live facts such as attached status, process status, socket status, and capability availability must be inspected live.

### LLM, history and execution ownership

Requests retry only the selected endpoint, without automatic cross-endpoint fallback.
Exact-model outgoing hooks under `llm/models` modify messages/tools. Provider
default and exact-endpoint response hooks run after codec envelope splitting
and before the common decoder; only that decoder creates executable ToolCallIR.
These are protocol adaptation hooks, separate from Core system observations.
Accepted L1 replay is the response authority; projection send receipts establish
admission only and contain no independent response payload.

LLM callers use the asynchronous generation/preflight contract directly. Optional
projection support is exposed through `projection_port`; projected sessions expose
the active attempt and owner fence without exposing private runtime records.
Generation plans contain endpoint specifications rather than ORM instances.
Per-call progress callbacks stay isolated across concurrent Bunshin/resident calls
and stop delivering when an asynchronous generation is cancelled.

Memory owns history storage. Consumers read `history` and perform compaction through
`history_root` contracts, with history transaction data defined independently of the
implementation. L2 updates retain the explicit `touch` and `top_of_mind` controls.

Execution recognizes declared result envelopes (`CapabilityResult`,
`ToolHandlerResult`, and invocation results), or validates raw output against the
tool schema. Objects that merely resemble an envelope are invalid raw outputs.
Execution extensions transfer only the framework state enumerated by
`adopt_host_state`; plugin-specific state remains with its implementation.

### Plugin and transport admission

Plugin entrypoints implement `build_plugin(context: PluginBuildContext)`. The host
passes one context and does not infer arguments from a factory signature. Update
external factories before activating this host version. `context.plugin_dir` and
`context.runtime_root` replace separate factory parameters; injected services stay
in `context.services`. Desktop emotion and OLED source entrypoints must be upgraded
together. Native shell's host-test LLM implements the asynchronous runtime contract.

Staged event-source, event-handler, prompt and control registries expose explicit
operations. Candidate registration remains unpublished until the generation commits.
Runtime-state participants declare readable schema versions and a restore completion
hook; a participant with no deferred work supplies a no-op completion hook.

Endpoint replacement transfers `EndpointPendingState` after candidate startup.
Socket-specific session and pending-delivery state is owned by `SocketPendingState`;
the source clears its queues only after successful import. Providers with additional
pending state implement the transport export/import/clear hooks. Provider-specific
authorization migration remains at the provider admission boundary.

Tool consumers obtain turn routing through `ExecutionRuntime.turn_io: TurnIOPort | None`.
Core validates this provider on registration. Artifact scope, attachment delivery,
LLM capabilities and reply binding have declared methods. LSP and MCP manager-facing
connector contracts expose health/diagnostic reads; MCP no longer reads a connector's
private stderr buffer.
