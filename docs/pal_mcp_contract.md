# Pal MCP Contract

This document describes the current `pal.mcp` implementation.

## Boundary

Pal plugins are the primary integration path. MCP is a strict external adapter for
conforming services; service-specific compatibility belongs in a Pal plugin.
Pal supports MCP **2025-06-18** only. Unsupported negotiated versions fail attachment.

PalCore does not understand MCP tools, prompts, stdio framing, cursors, server sessions, or child process details. PalCore only sees a detachable plugin that publishes Pal-native capabilities and declared skills.

Current boundary:

- `pal.mcp.manager` owns MCP server config discovery, stdio sessions, live discovery, calls, prompt rendering, and server lifecycle.
- `pal.mcp.plugin` owns the first-party detachable plugin that starts/stops the manager sidecar and publishes projections.
- `pal.mcp.compiler` compiles MCP runtime projections into Pal-native capability descriptors and declared skill descriptors.
- `Execution` owns capability registry, mounting, dispatch, and discovery.
- `SkillService` owns declared skill registration/removal.

MCP server tools and prompts are runtime projection, not durable truth. Persist server config, not the discovered tool/prompt list.

## Process Model

The MCP manager runs as a first-party sidecar process started by the MCP plugin.

```mermaid
flowchart LR
    PAL["Pal process"] --> PLUGIN["mcp plugin provider"]
    PLUGIN --> IPC["Pal MCP IPC client"]
    IPC --> MGR["MCP manager sidecar"]
    MGR --> CFG["runtime_root/plugins/mcp/*.toml|*.json"]
    MGR --> SERVER["External MCP stdio servers"]
    PLUGIN --> EX["Execution mounted subtree"]
    PLUGIN --> SKILL["Skill declared module"]
```

The sidecar isolates MCP stdio/process/session complexity from Pal. If MCP servers are slow or broken, the failure should stay in the MCP manager/plugin boundary.

## Config Discovery

Config root:

```text
runtime_root/plugins/mcp/
```

Supported files:

- `*.toml`
- `*.json`

Supported shapes:

- One server per file with `server_id`, `command`, optional `args`, and timeout fields.
- JSON-style `mcpServers` object for compatibility.

Template:

```text
python/pal/mcp/templates/stdio_server.toml
```

Current defaults:

- `startup_timeout_ms = 10000`
- `request_timeout_ms = 300000`
- `shutdown_timeout_ms = 5000`
- Pal-to-manager IPC request timeout: `300s`

The default protocol revision is `2025-06-18`. An older server may explicitly
pin `protocol_version = "2024-11-05"`; its initialize response must match that
pin. Messages still pass the vendored 2025-06-18 schema checks, so this supports
the compatible subset of the older revision without automatic negotiation.

## Lifecycle

Provider readiness precedes capability publication. Callable authority and discovery
snapshots are withdrawn before provider cleanup starts. Failed cleanup retains a fence;
it is not evidence that the provider has exited.

### Attach Manager

`op_module_mcp_attach` starts the sidecar, asks it to rescan config, fetches discovery snapshots, compiles projections, and refreshes the module capability/skill publication.

### Rescan

`op_module_mcp_rescan` makes the manager reread `runtime_root/plugins/mcp`, attach new enabled servers, detach removed/disabled servers, and refresh the Pal projection. Already attached servers retain their discovery snapshot. Quarantined servers are not retried by rescan.

### Detach Manager

`op_module_mcp_detach` stops the sidecar, clears the projection, unpublishes MCP capabilities, and unregisters declared MCP skills.

### Per-Server Attach/Detach

The plugin also exposes management capabilities for one configured MCP server:

- attach one server
- detach one server
- list configured servers
- read one server metadata and snapshot

## Tool Compilation

MCP tool:

```text
server_id + tool.name
```

compiles to:

```text
op_mcp_<server>_tool_<tool>
```

The MCP external tool name is preserved in metadata. The Pal canonical path is generated with underscore-safe names to avoid collisions across servers.

Tool schema rules:

- `inputSchema` must explicitly declare `type: object`.
- Missing/invalid schemas, malformed discovery, duplicate identities, or unsupported
  schema dialects reject attachment of the **entire server**. No partial tool list is published.
- Tool schemas use JSON Schema Draft 2020-12 (also the default when `$schema` is absent).
  Explicit Draft-07 input/output schemas are translated before registration:
  definitions, tuple items, dependencies and local references retain their validation
  semantics. Examples/defaults and literal values are not interpreted as schemas;
  the original discovery payload remains in `raw`. Mixed dialects and unsupported
  reference targets are rejected. See the [JSON Schema migration notes](https://json-schema.org/draft/2020-12/release-notes).
  Only local JSON Pointer `$ref` references are supported. Remote references, dynamic
  references and nested resource identities fail explicitly; nothing is fetched or repaired.
- Initialization, discovery, content blocks and optional standard fields use the vendored
  official MCP schema, including standard format checks. Legal extension fields remain allowed.

Tool result rules:

- MCP `isError=true` is a tool execution error, not a protocol error.
- Malformed responses, transport failures, and successful results violating `outputSchema`
  quarantine the server and withdraw its tools/prompts. Already dispatched writes remain
  outcome-unknown; there is no automatic replay, reconnect, schema repair or empty-success fallback.
- A valid JSON-RPC error response is reported as a remote error; like `isError=true`, it
  does not itself quarantine a conforming service.
- Stdio JSON messages have a 16 MiB reader limit. Oversized/unreadable framing is a protocol
  failure; diagnostic details state the reader failure rather than inventing a result.
- Tool error text is preserved in `CapabilityResult.text`, `structured.tool_text`, and `llm_text`.

## Prompt Compilation

MCP prompt:

```text
server_id + prompt.name
```

compiles to:

```text
skill_id: mcp_<server>_prompt_<prompt>
render capability: op_mcp_<server>_prompt_<prompt>_render
```

Prompt arguments are compiled to a string-based object schema. MCP prompt arguments are not treated as full JSON Schema.

MCP prompt skills are external declared skills:

- origin: MCP
- trust: external
- resident: false
- auto-inject: false
- requires render capability

Rendered prompt content is external procedure content. It must not be treated as system or developer instructions.

Prompt render results preserve MCP messages in structured output. Non-text content types are kept in `unsupported_content_types`; V1 does not silently flatten or drop them.

## Introspection And Operations

The MCP plugin exposes five management tools (external server tools are counted separately):

- `inspect_mcp_state`: resident host process/projection health; remains usable when the sidecar is unavailable.
- `list_mcp_servers`: configured-server summaries.
- `read_mcp_server(name)`: one server's configuration, discovery snapshot and diagnostics.
- `rescan_mcp_servers`: reread configuration and refresh the projection.
- `manage_mcp_server(name, operation=attach|detach)`: control one current server connection.

Attach/detach do not persistently change configured `enabled`. Rescan can attach
an enabled server again, but does not retry quarantined servers. After correcting
the cause and reconciling any prior external write, explicitly attach that server.
Already attached servers retain their discovery snapshot. Whole-plugin lifecycle
remains with `manage_plugin`; the old individual attach/detach tool aliases and
`prepare_mcp_image` are withdrawn.

## Artifact Inputs In External Tools

Artifact conversion belongs to the call adapter, not a separate model tool. The
server's original schema often says only `string`, which cannot determine whether
it expects a local path, a URL or encoded data. Declare the representation in the
local server TOML, using exact external tool and top-level parameter names:

```toml
[artifact_inputs.analyze_image]
image = "path"
```

The projected tool accepts the original string or `{"artifact_id":"..."}` at
that parameter. Original strings pass through. For a reference, the host obtains
the calling turn's conversation scope and resolves it through the Artifact owner;
unknown, expired, retired or other-conversation artifacts fail before external
dispatch. The model cannot provide a scope override or a fallback path in the
reference. Missing artifact service or turn binding fails without guessing.

Representations are `path`, `base64`, `data_url`, and `url`. `path` is the owned
local preferred representation; it is useful only to servers able to read this
host's filesystem. `url` uses a data URL from the same local bytes, as does
`data_url`: it neither hosts files over HTTP nor forwards credential-bearing
source URLs. A server requiring HTTP(S) exclusively needs a separate explicit
hosting integration; incompatible resolved values are rejected by its schema.
No network fetching is performed by this adapter.

Only declared top-level string parameters are adapted. Unknown tools/parameters
or non-string target properties reject configuration/projection; unconfigured
parameters, nested structures and prompt rendering keep their existing behavior.
The adapter preserves the original external schema and validates the resolved
arguments against it before dispatch. Conversion failures have a not-started
receipt. Converted arguments go directly to the server and are not returned as
an intermediate tool result. External results remain external data and may
include whatever the server returns.

Inline encoding reads at most 8 MiB per source, and the total adapted arguments
must fit within the sidecar frame budget. Larger files need a path-capable tool.
The mapping participates in configuration comparison and snapshot identity;
rescan applies mapping changes through the existing server lifecycle. Configuration
in the running runtime is not changed merely by editing this source repository.

## Safety

MCP annotations are hints, not policy truth.

External MCP capabilities must still go through Pal execution, discovery, approval, and risk policy. MCP must not bypass capability governance.


## Reviewed discovery guidance

A server config may declare `tool_guidance` overrides keyed by the exact external tool
name. These are local configuration, not instructions supplied by the external server:

```toml
[tool_guidance.readFile]
search_terms = ["read", "file", "files", "document", "documents"]
use_when = "Read a document from this configured repository."
do_not_use_when = "The requested document belongs to another repository."
```

For a multiplex tool, `search_enum_fields = ["operation"]` includes that input property's
string enum values. Do not list format/value enums as operations. CamelCase names retain
word boundaries; long aliases reserve space for the operation. Routing always uses the
original external name. Default guidance is explicitly generated; it does not claim
service-specific conditions have been reviewed.

## Failure fidelity

Attach and rescan return actual server outcomes, including partial rescan failures;
manager health is separate from attachment success. Failed attachment retains its
exception chain, stderr path/tail and exit code. A failed process cleanup fences automatic
replacement across config removal/recreation and manager restart. Quarantine state is
retained in `data/mcp/quarantine.json`. After fixing a protocol/service fault and reconciling
uncertain writes, explicitly attach the server. If cleanup failed, attachment remains blocked:
confirm the retained process exited, then clear that server's quarantine entry with the manager
stopped. Config edits, rescan and manager restart are not evidence of process termination.
Stderr logs are private temporary files retained for diagnosis; OS temporary
storage cleanup may remove them. Inspect reported paths promptly when needed.

Call responses validate the JSON-RPC envelope and MCP content structure before tool
outputSchema validation. Malformed responses to dispatched writes are failures with
unknown effects, requiring reconciliation. Explicit valid empty content is allowed.
Protocol reference: https://modelcontextprotocol.io/specification/2025-06-18/schema

The protocol schema is vendored from the `2025-06-18` tag of
`modelcontextprotocol/modelcontextprotocol` (`schema/2025-06-18/schema.json`), with its
MIT license in `python/pal/mcp/SCHEMA_LICENSE.txt`. Runtime validation requires no network.

## Installed native resident

The installed `mcp` service opts into `service.v1` through the provider
`pal.plugins_builtin.mcp.native_tools` in the `modules` array of
`config/native_tool_providers.json`. The service must be enabled.
An attachment starts its own Manager and waits for initial discovery.
An occupied endpoint prevents attachment. A lost Manager invalidates calls
through that attachment. Reload the plugin to replace a lost Manager.

The snapshot publishes discovered tool calls, prompt rendering and
`inspect_mcp_state`, `list_mcp_servers` and `read_mcp_server`. The resident
retains the fixed direct tool surface. The plugin validates external schemas
locally. A successful call with invalid declared output reports an applied
effect and prohibits retry. Only the projected output enters the validation
diagnostic.

Each configured artifact input binds to the Artifact service for that
generation. Artifact derives the scope from the active turn. MCP converts
the owned local representation, checks the original server schema and
enforces the transport size limit. With no Artifact service, literal
parameters still work. Artifact references fail before dispatch. Removing
or replacing Artifact leaves outstanding calls on their original binding.

Run `rescan_mcp_servers` or `manage_mcp_server` as a single tool call.
The Manager updates its connections. The resident then stages the service's
new discovery records and publishes the route and search tables together.
A protocol failure that quarantines a server also requests a refresh.
A successful refresh preserves the Manager PID. Snapshot publication can
fail after a Manager change, for example when a new direct declaration
would alter the frozen surface. In that case inspect the Manager state,
correct the configuration and rescan. Existing unaffected routes stay live.

Each connection receives a fresh attachment ID, including reconnects with
identical discovery results. Native tool calls and prompt requests use
bound RPCs. The Manager checks the ID under the server lock before stdio
dispatch. A stale request is rejected with a not-started effect. Attachment
IDs are internal to the Manager and its plugin.

The MCP plugin publishes each prompt manual with the corresponding
render tool. Skill observes the same generation for search, read and
explicit injection. A prompt manual identifies the external source and
the render action. Discovering or injecting the manual never calls the
external prompt service. Detaching or quarantining a server withdraws
both the render tool and its declaration.
