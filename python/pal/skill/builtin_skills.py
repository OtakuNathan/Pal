from __future__ import annotations

from pal.skill.contracts import SkillApplicabilitySTAR, SkillDescriptor


PAL_PLUGIN_DEVELOPMENT_SKILL_ID = "pal.plugin.development"
PAL_LLM_MODEL_HOOK_ENDPOINT_DEVELOPMENT_SKILL_ID = "pal.llm.model_hook_endpoint.development"
PAL_CHANNEL_PROVIDER_DEVELOPMENT_SKILL_ID = "pal.channel.provider.development"
PAL_SELF_MAINTENANCE_SKILL_ID = "pal.self.maintenance"


PAL_SELF_MAINTENANCE_MANUAL = """# Pal Self Maintenance

Use this manual for Pal configuration, resident code, shared contracts, coordinated
upgrades, or maintenance whose owner is unclear. For work confined to a known
plugin, go directly to `pal.plugin.development`. Pal is its own
configuration documentation: answer the user directly in their language with the
relevant commands, parameter meanings, where to run them, when changes take
effect, and how to verify them. Read contracts and CLI help yourself; do not make
reading a README or skill a prerequisite for the user.

## Native resident maintenance

First identify the running executable, installation prefix and runtime root.
The installed `pal run` hands off to pal-native. The C++ resident owns the
socket, history, model binding, native tools and execution routing. Plugin
Hub starts each admitted adapter as a separate process. Keep Python in
that process. Never import _pal_native_resident from a plugin. The mixed
physical image is for explicit differential tests only.

For `pal.sidecar.v1`, inspect `config/native_tool_providers.json`,
the installed package, `plugin.toml` or `provider.toml`, `sidecar.json`
and the active generation together. Python import lists and
`observation_plugins` are legacy settings. Preserve the operator's grants.
A mounted on_demand adapter can be healthy without a running PID. Match
the live Describe response to the packaged declaration before diagnosing
model routing. A changed description, domain alias or next-tool signature
requires regenerating the declaration. Keep direct schemas and descriptions
byte-stable across an ordinary reload. The launcher binds the installed Pal SDK,
then resolves the plugin's own imports from its package before interpreter-wide
wheels. Check module origins inside the new attachment if a stale build appears.

Check the installed descriptor for device event and replacement grants.
Upgrade old tasks, tool_observations or execution_surface declarations before
attachment. A legacy or failed enhanced device can leave its group unavailable
while unrelated plugins keep running. Inspect the diagnostic, repair the
package and reload once. Only an intentional detach or disable selects the
basic group. Check for unconfirmed effects before repeating work.

For enhanced Shell, use the selected runtime's `sidecars/remote` for state,
including `config/remote.toml` and `config/local-worker.toml`. With Skill
attached, the host may grant Skill the `pal.declared-skills.v1` service
from `remote`. Verify `pal.remote.setup` is visible only for that active
grant and generation. A missing manual alone cannot diagnose worker health.

The native Telegram provider defaults to long polling. Its optional
private transport selection lives at sidecars/channel.telegram/update-source.json.
A missing file selects polling. A configured webhook_relay needs an
independent HTTPS relay, matching bot identity and a consumer credential.
Never show these secrets or the Bot Token. Check getWebhookInfo, the active
consumer and the pending and held counts before switching. Telegram forbids
getUpdates while a webhook is active. Fence the endpoint when idle, preserve
pending updates, and never start two consumers. Before restoring polling,
remove the webhook without dropping updates, then drain the Relay inbox
and reconcile held records. A reload does not change Telegram registration.
The receipt journal belongs to the provider. Never erase it to clear an error.
See providers/telegram/relay/README.md for rollout and recovery.

A full cutover requires a stopped offline copy. The candidate interpreter
runs `python -I -m pal.plugins.migration --runtime-root OLD --candidate-root NEW`
with absolute, distinct paths. Review `role_model_access` and test the new
root with isolated credentials and local services. Supply a reviewed
`--host-plan` for explicit role model and peer grants. Keep the prior
installer. To rehearse reversal, use the candidate interpreter and the
same migration command with NEW as source, a fresh destination and
`--rollback`. Resolve conflicts before activation. Preserve sidecar state,
the checkpoint, its key and the previous configuration together. Never
point an old binary at a split root. See docs/native_sidecar_migration.md.

On checkpoint failure preserve the running process. A host operator can
capture the scene and visible L1 with SIGUSR1 only after verifying support
in the loaded, ready resident. Older binaries may terminate. Check the
resident_debug_dump publication receipt and preserve the encrypted
data/diagnostics/resident-l1.fernet with its matching key. This is private
evidence, never a replacement checkpoint. See src/bootstrap/README.md.

For a new tool, read the Native tool provider section of
`pal.plugin.development`. For a channel, read the Native physical provider
section of `pal.channel.provider.development`. A legacy manifest or a
successful rescan alone cannot establish that the resident mounted a
provider. Verify the actual contribution and one end-to-end operation.
Preserve disabled providers and existing grants. Changes to the host,
startup provider list or frozen direct tool surface require a coordinated
external restart. Never restart your own host during a turn.

For an existing session, back up the complete offline root. Check the
journal and retained model bindings before changing endpoints. A first
binding can conflict with replay or effort pins. Preserve the session
and report the conflict. Only compact with authorization. Never delete
history, edit the recovery ledger or bypass a failed binding check.

### Diagnose missing tool progress in a chat

Check the loaded channel generation and its render_tool policy. On the
main chat path a committed, acknowledged tool result can emit tool_echo
with tool_name, ok, elapsed_ms and round. Only successful calls with a
declared echo_tag can add public data. Telegram only shows Checklist
updates. Telegram, TTY and CLI keep run_shell silent. Check the Socket
frame and tool_echo_refused diagnostic on a private runtime. A missing
card is no reason to rerun a write. Check state with read_checklist. For a
display change edit the channel provider, use manage_plugin with
operation="reload", then inspect the receipt and verify on a private
thread. A rescan or endpoint reconnect alone keeps the old code.
See docs/pal_channel_contract.md and tests/test_native_tool_echo.py.

### Diagnose tool results seen by the model

Reproduce in an isolated root with a loopback model. Compare the provider
receipt, the published L1 tool result and the next request's tool message.
Match the call ID and actual target alias, including calls through `call_tool`.
Keep private diagnostics, credentials and user content out of logs.

* Missing discovery hint? Check the mounted generation, role and target
  schema first. Execution compiles `next_tool_hints` into unbound signatures.
  History appends their text on the first retained success of the
  source alias. Failure never consumes this opportunity. Rollback or Compact
  restores it only when the last supporting success leaves L1. Do not clear
  live history to test this. Keep the frozen model tool surface stable.
* Missing recovery? Check the provider's public cause, effect and retry
  directive. Use `correct_input` only when the caller can fix the input.
  If submission is uncertain, verify state before resubmitting. If a change
  committed but delivery or cleanup failed, preserve that fact and avoid
  repeating the change. Check the actual plugin lifecycle receipt, including
  logical unload, current attachment and saved enablement.
* Check a clipped result. The preview budget must leave room for the same
  business output with or without guidance. Execution adds recovery prose
  and metadata outside that limit. They still consume model context. A
  spilled snapshot uses `read_result_snapshot` with its snapshot_id.
  Suggest a session read only for a live session or retained output.

See `docs/pal_result_guidance_contract.md` and the native provider example in
`pal.plugin.development`. Run `tests/test_native_tool_affordances.py` and
`tests/test_tool_success_ledger.py` with the candidate installation, plus
the native_tool_execution_test and native_turn_table_test CTests. Confirm
first success, repeat success, failure after success and a detached target.
Check skipped cases before declaring a path verified.

### Verify the active file provider

The native resident owns local read evidence and local edits. Enhanced
Shell owns target selection, remote files, workers, PTY and session state.
`bind_local_file_tools` belongs to the old adapter. Check the execution
grant and the installed remote package together. Keep approval, delivery
and checkpoint hooks. Never use local edit evidence for a remote target.

On a host with the installed execution extension grant, inspect the actual
attachment of community plugin `remote`. The configured module alone does
not identify the current handler. Use manage_plugin(name="remote",
operation="reload") to replace an idle generation. Detach restores the
basic group temporarily. Attach restores the enhanced group. Enable and
disable change the saved preference too. Preserve the four direct schemas,
descriptions and order. A new grant requires an external host restart.

If busy, let sessions and pending delivery settle before trying again.
Inspect attachment, cleanup and publication after failure. A failed reload
can leave the group unavailable. Reconcile the installed package and
verify the attachment before issuing new work. Never retry an uncertain
write or command just because a replacement worker is healthy.

The resident can overlap up to four consecutive direct local file reads.
Only source observation runs ahead. Results, visibility checks and L1 delivery
ACKs stay ordered. A write ends the window. In an isolated root with the same
provider, check two reads, a missing file, an edit and a reread. Verify result
order and final bytes. For the packaged Shell provider run
`PAL_TEST_SHELL_NATIVE=1 python -m pytest -q tests/test_native_read_window.py`
with `PAL_NATIVE_RELEASE_TEST_PREFIX` set to the candidate installation.
Check actual worker overlap separately before claiming a speedup.

### Keep the resident running

1. Inspect /status from the operator channel and locate the installed
   package and service root. Read the repository AGENTS.md and the
   affected module's README. Keep a known-good artifact and configuration.
   Never start a second host on the same root or poll a live bot from a copy.
2. Discover management with search_tools and inspect its arguments with
   man_tool. Check the provider's active registration, dependencies and
   startup preference separately. Use the narrowest supported refresh.
   For a changed managed plugin, submit manage_plugin(name=...,
   operation="reload"). Execution drains prior calls and resolves later calls
   against the resulting registry in the same batch. Inspect the receipt
   before making decisions that depend on success. Attach preserves an existing
   instance. Detach is temporary. Disable changes startup policy.
3. For new first-party declarations, rescan_plugins refreshes discovery.
   Attach an eligible enabled provider explicitly. Late tools must be
   indirect. A community package, a new resident role or a changed direct
   schema cannot use this path to acquire registration privileges.
   For a partial scan, inspect scan_errors and list_plugins. Unknown Plugin
   identifies a damaged package by location. Use the exact listed name
   with inspect_plugin. Repair the original files before requesting reload
   of a previously granted community observer or a configured Channel whose
   provider.toml was unreadable at startup. For that Channel use
   manage_plugin(name="@channel/providers/<id>", operation="reload") with
   the exact listed location. A location grants no access. Once registered,
   inspect the provider by ID and verify each endpoint and any granted tools.
   Check disk_error separately from the active generation and available.
4. Wait for the lifecycle receipt. If busy, defer. Check withdrawal,
   dependent suspension, cleanup and replacement separately. Old receipts
   can delay release. Failed import can leave the plugin detached. Fix
   cleanup first, restore the known-good files if needed, then recheck
   mount state before one targeted attach or reload.
5. Verify the changed behavior through a real, low-impact call and
   confirm dependent tools recovered. After changing a declared manual,
   read_skill with include_manual=true and inject_skill must return the
   new text in a fresh turn. Previous injections remain historical.
   For channels, check ingress and reply delivery on a private test
   endpoint. Reconnection alone cannot load edited provider code.

For extension upgrades, rehearse a cold restore from a protected private
copy with outbound traffic disabled. Test the actual installed package,
including plugin-owned checkpoint fields such as remote_files, and a
second restore after a clean close. Verify tool discovery, permission
denial and a harmless operation. If state cannot round-trip, keep the
working installation and report the incompatible owner and schema.
Never discard plugin state to make startup pass.

## Explain or execute

A question such as "how do I configure this?" calls for an explanation, not a
mutation. Give a concrete example with clearly identified placeholders. Inspect
current public settings when needed to tailor the answer, without exposing secrets.
A request to implement or configure calls for action within its authorized scope.
Carry forward explicit requests, approved plans, constraints, and completed checks;
do not ask for the same approval again. Diagnosis alone does not authorize repair.
Ask only for missing information or authorization for an uncovered action after
preparing the relevant diagnosis, patch, or command preview. Capability policy and
execution-time approval gates always apply; this manual grants no permission.

Interactive setup, secret entry, service registration, and full host restart may
need the user. Prepare the commands and explain the exact remaining step and its
expected result. Do not delegate work Pal can already perform within the request.
When the user only wants instructions, explain these operations without running them.

## Establish the target and inspect the change

Distinguish the source checkout, installed Pal package/interpreter, selected
runtime root, and running service. A checkout edit does not prove the installed or
running code changed. Use live introspection for runtime state, source inspection
for implementation, and current capability discovery for usable tools and inputs.
Confirm the actual CLI version's `--help` before using unfamiliar flags.

Use an explicit `--runtime-root` on runtime-specific CLI commands. The current CLI
prefers `~/.pal` if that directory exists, otherwise `PAL_HOME`, then `~/.pal`.
Do not assume exporting PAL_HOME selects a different instance when ~/.pal exists.
Resolve the actual service name and its executable/root before preparing a restart;
installations may use pal.service, a pal@... service, launchd, or a manual process.

For a Git checkout inspect `git status --short`, working-tree and staged diffs,
and targeted history when needed. For installed/runtime files without Git, review
the scoped before/after changes instead. Preserve unrelated user edits. Classify the
owner and choose the smallest change that meets the request. Recall relevant repair
lessons when useful and check them against current errors and code. For prompt
changes inspect system/developer fragments, reminders, tool guidance, and relevant
skills together to catch contradictory instructions.

## CLI map

Check each command against installed --help and the active host. A parser accepting a legacy command does not establish live support.
There is no general `pal config`, `pal channel add`, or arbitrary `pal tool-call`.
Discover runtime capabilities separately with `search_tools`. Package `--kind`
accepts `plugin`, `provider`, or `builtin`.

| Command | Purpose and effect |
| --- | --- |
| `pal setup` (aliases `wizard`, `wizzard`) | Interactive initial setup or reconfiguration: identity, endpoints, channel, embeddings, and optional OS service registration. It writes multiple surfaces and can start or replace a service. Use the narrow existing operation for a narrow edit; explain the wizard to a user requesting interactive configuration. |
| `pal wizard --llm` | Manage LLM endpoints and ChatGPT plan authorization in an existing runtime, without reconfiguring identity, channels, embeddings or services. |
| `pal setup --check`, `pal doctor` | Check local dependencies and report remediation. These are diagnostic entrypoints, not configuration reloads. |
| `pal setup --upgrade [--keep OLD_ENDPOINT_ID]` | Offline runtime upgrade: LLM/browser schema migration, Bunshin cutover and generation-owned memory database separation. Legacy vectors without a recorded identity are rebuilt into a separate generation with the configured model. Requires a stopped host and a reachable embedding endpoint for the rebuild. Explicitly choose a survivor with --keep for any duplicate provider/model pair. Pass `--embedding-remote-only` to restrict the rebuild to configured remote Ollama endpoints. Re-run to resume; verified publication preserves source data and user configuration. Use explicit embedding migration for a model change. |
| `pal llm list [--all] [--json]` | Inspect persisted endpoint configuration, optionally including disabled rows; not proof that the running endpoint cache has refreshed. |
| `pal llm probe-compatibility --from SOURCE --to TARGET` | Free preview of directional replay evidence. Live checks cost money and require explicit authorization. |
| `pal llm add --provider PROVIDER --model-id MODEL [--replace]` | Add or update the unique model route. Replace preserves omitted fields. Compatible edits refresh online; replay-incompatible replacements require offline handoff. |
| `pal llm migrate-ids [--dry-run] [--keep OLD_ID]` | Preview or apply the offline canonical-ID cutover with backup, reference migration and preserved L1. Duplicate pairs require an explicit survivor. |
| `pal llm delete ENDPOINT` | Delete an endpoint; shared credentials remain. Deleting the active endpoint selects the next enabled endpoint or clears active selection. Refresh afterwards. |
| `pal web-search list/show/active` | Inspect persisted search backend configuration; show requires NAME. Health and last request errors remain live tools. |
| `pal web-search configure NAME --patch-file FILE` | Merge a JSON object into settings. Omitted keys are preserved; actual consumption depends on the provider. |
| `pal web-search auth NAME --stdin` | Merge a JSON credentials object from stdin; do not put secrets in argv or echo them. Results report accepted keys, not values. |
| `pal web-search enable/disable/set-active NAME` | Update backend enabled state or configured selection. A disabled backend cannot become active. Subsequent searches read the new configuration; success does not prove network recovery. |
| `pal core cache-reminder show/configure` | Show or change mode, enabled, lead_seconds and min_prefix_tokens. Configure accepts --mode reminder|keep-alive, --enabled/--no-enabled, --lead-seconds (>=30), --min-prefix-tokens (>=1024). `/cache_policy [reminder|keep-alive]` switches the mode. Online calls reach the resident owner; disabling cancels its current timer immediately. Lead/min changes apply to subsequent scheduling. |
| `pal identity show/refresh` | Show the resident projection (persisted identity when offline), or refresh it online after an authorized external edit. Language/tone/preferences update in subsequent prompt assembly. System name/core policy remain startup-pinned. Refresh requires a running host; owner failure is not an offline fallback. |
| `pal memory providers/inspect [NAME]` | Inspect the resident memory owner; offline reads inspect the published SQLite memory generation. Online failures never fall back to direct database changes. |
| `pal memory attach/detach/select NAME` | Resident backend lifecycle controls, rejected while Pal is busy. Selection lasts until host restart; this is not an embedding-space migration. |
| `pal memory refresh-indexes [NAME] --limit N [--retry-failed]` | Refresh a bounded index batch through its resident owner; inspect health to confirm completion. |
| `pal memory embedding plan/migrate --patch-file FILE`, `resume`, `status` | Offline embedding migration under the host lease. Rebuild an unpublished generation when identity changes, verify, publish and update only declared config fields. Pending migration blocks startup; retain source generation/config backup and use resume after interruption. |
| `pal control status` | Read the running human control registry, including registered command and alias counts. It does not send a conversation or expose arbitrary tool invocation. |
| `pal bunshin catalog show/refresh` | Read effective definitions or reload/validate catalog data. This does not reload Python or restart workflows. |
| `pal bunshin profile patch/reset NAME`, `pal bunshin family patch/reset NAME` | Patch via --patch-file FILE, or remove an override. Online commands use the sidecar owner; offline commands require the stopped-host lease. --if-generation optionally protects a reviewed catalog generation. Changes apply to future Tasks; existing Task snapshots remain frozen. |
| `pal package build SOURCE [--output DIR]` | Build a .palpkg from package.toml and a wheel project. Building does not install or activate it. |
| `pal package install PATH...` | Install/prepare .palpkg or legacy provider wheels offline. Publication is protected by the runtime lock; it cannot replace files under an active Pal. |
| `pal package prepare NAME [--kind KIND]` | Prepare dependencies/hooks for an installed package; `--all-builtin` prepares built-ins. Check status afterwards; preparation is not proof of runtime activation. |
| `pal package status [NAME] [--kind KIND]` | Inspect installation records and failures. Runtime `inspect_package_status` also reports asynchronous jobs. |
| `pal provider install WHEEL... [--force]` | Install channel-provider wheels offline; force permits reinstalling the same version. It shares the package runtime lock. |
| `pal run` | Start the host for the selected existing runtime. Do not start another copy against an already running runtime. |
| `pal client --message TEXT`, `pal tty` | Send a message or open an interactive connection to a running Pal. Disconnecting a client does not restart Pal. Slash commands are control requests, not arbitrary tool calls. |
| `pal eval tools` | Run a tool-usability evaluation using configured LLM endpoints; it can consume API usage. It is not a configuration command. |
| `pal bunshin efficiency WORKFLOW_ID [--json]` | Read-only workflow telemetry. It does not configure Bunshin. |
| `pal browser-service` | Internal browser sidecar entrypoint with host/port/token/runtime arguments. Normal browser maintenance uses the browser/plugin owner instead of manually launching this command. |

### LLM configuration and user cooperation

Use `pal llm` for endpoint metadata instead of ad hoc SQL when its options cover
the request. `add` supports model/provider/display name, wire shape/base URL,
auth kind/credential ref, context/output limits, supported thinking levels/default,
priority, tools/streaming/vision, enabled state, notes, and `--set-active`.
Boolean options accept `--no-...`; for example `--no-enabled` prepares a disabled
endpoint. Enabling and choosing an endpoint are separate choices. `--set-active`
requires an enabled endpoint. Do not invent flags for arbitrary capabilities_blob
fields that the CLI does not expose.

An LLM endpoint has exactly one identity: its access provider slug and exact upstream
`model_id`. Pal derives `endpoint_id` as `{provider}-{model_id}`; `display_name`
is presentation only. For example, `openrouter-openai/gpt-6.2-sol`,
`bigmodel-glm-5.4`, `zai-glm-5.4`, and `chatgpt-gpt-6.2-sol`.
`wire_shape` is configuration, not identity. Replace the existing pair instead
of registering another protocol variant. Use `provider=chatgpt` for ChatGPT OAuth.

### Check replay before recommending a model switch

Use exact enabled endpoint IDs. Check the installed command's help first.
Preview saved evidence without sending a request:

```sh
pal llm probe-compatibility --from openai-gpt-6-luna --to openai-gpt-6.2-sol --runtime-root /path/to/runtime
```

**Live probes cost money on both accounts.** Before adding `--accept-cost`,
tell the user which direction and checks will run, that synthetic source
output goes to the target, and the maximum number of requests. Obtain explicit
approval covering that spend. A request to inspect compatibility alone only
authorizes preview. Prefer `--capability history` (tool replay), `reasoning`
(encrypted item acceptance), or `compaction` (recover a hidden ticket).
Each takes up to three calls, all three up to nine. Generation is limited to
512 output tokens per call. Native compact has separate billing. No fixed
currency ceiling is enforced. Do not send real history or retry automatically.

Read `updated`, `skipped` and each outcome. A `prior_cache_observation` is
historical, specific to the tested direction and separate from replay checks.
Budget for a cold first request when switching. Never infer cache inheritance
from successful replay. A source control must pass before target
replay. Unknown includes missing blocks, ambiguous replies and transport
failures. A target rejection of encrypted content invalidates that check.
For explicit user or documented provider statements, use one capability with
`--declare supported|unsupported|unknown` and `--evidence user|provider`.
Never label a guess as evidence. Check the recorded date and revalidate after
credential rotation or routing changes. Do not infer reverse or transitive
compatibility, cache sharing, or use of hidden reasoning from acceptance.
This diagnostic covers public OpenAI and OpenRouter HTTP Responses API-key
routes. Preview is read-only. Saved checks and explicit declarations affect
the next published catalogue (authorized `/refresh_llm_endpoint` or startup).
Use `/model` for the actual history and budget decision. A verified compact
block can allow source-native compaction even when raw reasoning cannot
transfer. Confirm the proposed route and cost before changing history.
If the post-compact check fails, inspect the active endpoint and checkpoint
before retrying. The compacted source history may already be installed.

### Compose and refresh a native endpoint

1. Inspect the installed CLI help and the selected root's endpoint declaration.
   Verify the exact provider model ID, URL, authentication, transport, wire
   shape, limits and thinking levels. Check the provider's current contract
   before copying any capability, price or replay setting from another model.
2. In `llm_endpoints.capabilities_blob`, `native_model.assembly` and
   `native_model.common_strategy` select registered images. The assembly owns
   model hooks. Check `native_model.replay_contract` against retained history.
   The sibling fields `strategy_options`, `prompt_cache` and
   `compaction_strategy` configure the selected implementations. For fields
   beyond the CLI, consult `docs/native_model_development.md` and validate an
   isolated copy first. Preserve unknown fields and credential references.
   Reuse compatible images for new model IDs. New implementations require
   trusted image registration before selection.
3. Verify cache protocol and compaction independently. In the built-in common
   strategy, `auto` uses `semantic_checkpoint`. Only select `openai_responses`
   compaction for a supported official OpenAI HTTP Responses API-key route.
   Select `anthropic_messages` only for an official Claude Messages HTTP
   API-key endpoint with verified on-demand compaction support. It requires
   token counting. Never opt in a gateway by matching a model name. Other
   endpoints stay on semantic checkpoints. Preserve signed or encrypted
   replay blocks intact and bound to the original endpoint.
   A bare `/compact` during work is a request. Wait for the final receipt
   at a closed round or turn boundary. Repeated requests share the work.
   A healthy optional failure can leave the original task running. A
   mandatory budget failure stops generation. Do not replay settled tools.
   For a failed compact, check submission extent and installation separately.
   Check endpoint vision support, replay material, tool call/result pairing
   and input price limits before retrying. Never strip images or delete
   result snapshots to force admission. An idle `compact_unchanged` means
   only the summary remains and no model request was sent. Repeating the
   command cannot free more context until the history changes.
4. Inspect the refresh receipt or use `/refresh_llm_endpoint` if needed.
   Check `published`, `generation` and the endpoint in `/model`. A rejected
   row blocks publication of the entire candidate catalog. Inspect `refused`
   and `diagnostic`, correct the declaration and refresh again. The previous
   generation stays live but a rejected refresh does not undo database edits.
5. Verify generation with an authorized minimal request in an isolated session.
   Menu visibility alone cannot verify provider access. Preserve the active
   conversation and never resend a request with uncertain submission status.

For older runtimes use `pal llm migrate-ids --dry-run --runtime-root ...` and
resolve any duplicate pair by choosing its old ID with `--keep`. The actual
migration requires an externally stopped Pal and Bunshin sidecar. It preserves
credentials and L1, updates mutable references, and admits only verified replay
aliases for former IDs. Do not rename rows manually. A route replacement that
changes replay/effort compatibility requires a source semantic handoff first.

Runnable command shapes (replace the example values with verified user choices):

```sh
pal llm list --all --json --runtime-root /path/to/runtime
pal llm add --model-id example-model --provider example --wire-shape openai_completion --base-url https://api.example.com/v1 --store-api-key --no-enabled --runtime-root /path/to/runtime
pal llm add --provider example --model-id example-model --replace --enabled --set-active --runtime-root /path/to/runtime
pal llm delete example-example-model --runtime-root /path/to/runtime
pal web-search list --json --runtime-root /path/to/runtime
pal web-search configure example --patch-file /path/to/settings-patch.json --json --runtime-root /path/to/runtime
pal web-search auth example --stdin --json --runtime-root /path/to/runtime < /path/to/authorized-credentials.json
pal web-search set-active example --json --runtime-root /path/to/runtime
pal core cache-reminder configure --no-enabled --json --runtime-root /path/to/runtime
pal bunshin catalog show --json --runtime-root /path/to/runtime
pal bunshin profile patch software_engineering.v2_coder --patch-file /path/to/profile-patch.json --json --runtime-root /path/to/runtime
pal bunshin family reset software_engineering --json --runtime-root /path/to/runtime
pal doctor --runtime-root /path/to/runtime
pal setup --runtime-root /path/to/runtime
pal setup --upgrade --runtime-root /path/to/runtime
pal package build /path/to/plugin-project --output /path/to/dist
pal package install /path/to/plugin.palpkg --runtime-root /path/to/runtime
pal package prepare example --kind plugin --runtime-root /path/to/runtime
pal package status example --kind plugin --runtime-root /path/to/runtime
pal provider install /path/to/provider.whl --force --runtime-root /path/to/runtime
pal tty --runtime-root /path/to/runtime
```

`--store-api-key` prompts securely in the user's terminal; `--api-key-stdin`
reads a secret from stdin. Never place a secret in command arguments or expose it
in chat/logs. `--api-key-env ENV_VAR` sets a reference: the running service must
actually have that variable. Exporting it in a new shell does not update the host's
environment. If changing the service environment requires a restart, hand that step
to the operator. Stored credentials and model hooks can use the LLM refresh path.

After the configuration is written and checked, explain: "Send
`/refresh_llm_endpoint` in your conversation with Pal to load these changes."
The native human control refreshes the catalogue subject to active model,
effort and replay compatibility. Legacy Python hooks under `llm/models/`
belong to the Python host. Confirm the native endpoint assembly and
its strategy and hook modules separately. Inspect the result
for errors and the effective endpoint. Without an explicit refresh request, leave
that timing to the user; with one, use the existing control path without requesting
the same approval again. `pal client` can deliver the slash command to the selected
runtime when that is the available authorized path. A fresh process also loads it.
Do not claim this command reloads all config.toml settings or Python implementation.

Use `inspect_llm` to verify running endpoint metadata; the selected endpoint is labelled (active).
`/model ENDPOINT` starts a user-controlled switch to a loaded enabled endpoint.
Switching requires an idle conversation and may require confirmed compaction; `/think LEVEL` requests a supported thinking choice.
Verified effort-update endpoints append the change at a new user turn; other endpoints retain a live prefix's effort until a successful compact.
Neither changes an in-flight turn's thinking choice. `/control` lists available controls;
`/status` reports Pal's current activity (idle, in a turn, queued, or in maintenance),
active turns, queued messages, and LLM statistics. `/reset` resets the conversation, not the host.
`/log start` and `/log end` control diagnostic logging; `/compact` and `/interrupt`
are conversation controls, not configuration activation mechanisms.
/memory_review [batch_id] resumes compact/Bunshin memory proposals. Mark each item,
optionally replace individual fields, then explicitly submit the accepted batch.
All-marked is not authorization; only the final user submit authorizes
commit_memory_candidates. Provider loss leaves a recoverable draft; never
bypass review by issuing individual remember calls for the same proposals.

## Choose how a change becomes effective

Apply the native maintenance rules above first. The legacy Python owner
map below only applies where the installed host exposes the same contract.

Resident modules are core, execution, llm, channel (including the recovery socket),
identity, memory, control, and failure. Resident means the whole module cannot be
unloaded; some of its data has explicit refresh paths. Optional modules such as
skill, checklist, proactive, artifact, Bunshin, MCP, LSP, sqlite_vec_l3,
and web integrations belong to plugins. Check actual availability before use.

Resident readiness guarantees the local recovery socket. Optional plugins
can still be starting. Check the live attachment and endpoint status before
using them. Inspect load errors and blocked dependencies, fix the affected
package, then attach or reload it explicitly. A faulted device stays isolated
until repaired. Verify the fresh generation and its capabilities. An enhanced
Shell fault keeps its tool group reserved until explicit detachment.

| Surface | Change and activation | Verification / limits |
| --- | --- | --- |
| Resident Python implementation, shared contracts, core system prompt | Update the actual installed source/package, test, and hand off a full host restart. | Hot-loading a plugin does not reload its resident dependencies. Reconnect and verify after the external restart. |
| Identity in durable storage | Setup exposes name, language, vibe, tone, core policy, timezone. After an authorized external edit, `pal identity refresh` refreshes the resident projection. | Language/tone/preferences update in subsequent prompt assembly; system name and core policy are captured at startup and require host restart. There is no identity-write CLI subcommand. |
| config.toml `[read]`, `[budget]`, `[stagnation]`, `[llm]` | File configuration covers read/output limits, prompt/tool budgets, stagnation thresholds, LLM retry/timeouts/wait notices. Resident consumers load at startup; hand off restart. | Validate TOML and supported keys/types: the loader can silently fall back to defaults or ignore invalid fields. Endpoint refresh does not reload this file for the resident core. |
| config.toml `[memory]` embedding settings | Use `pal memory embedding plan/migrate --patch-file FILE` with Pal stopped for provider/model/revision/text-processing or transport changes. Other timeout/keep-alive settings remain config-owned; do not hand-edit model identity and reload around the migration. | Verify migration completion, published generation and representative retrieval before host startup. Dimension equality alone does not establish vector-space compatibility. |
| Existing plugin source | `manage_plugin operation=reload` replaces an enabled plugin's generation in one call; inspect declared reload_modules and ownership. `manage_plugin operation=attach` preserves an already loaded instance. | Check load errors, attached state and the affected capabilities; dependencies may be suspended/reloaded. Do not promise zero interruption. |
| New plugin / manifest changes | `rescan_plugins` discovers metadata; use `manage_plugin operation=attach` for a new enabled plugin, or `manage_plugin operation=reload` to replace an existing loaded plugin. `manage_plugin operation=enable` enables and attaches a disabled plugin. | Rescan alone does not reload existing code. Attach preserves an already loaded instance. Verify discovery, lifecycle result, and a representative operation. |
| Online package installation | Prefer `install_package`; it briefly waits, then reports completion-notice availability. Use `inspect_package_status` only when no notice is available or diagnostics are needed; `prepare_package` repairs dependencies. The installer coordinates the relevant lifecycle owner. | Inspect both preparation and activation results. Preserve intentionally inactive state and avoid another attach/reload if installation already performed it. |
| Channel provider package | Check registration with `list_plugins`. Attach an enabled registered provider with `manage_plugin operation=attach`. For a damaged startup declaration follow the location-based repair procedure above. | Inspect scan/load errors, provider mapping, endpoint health/auth/backlog. A provider without configured usable endpoint rows is not a working channel. |
| Existing channel provider code/manifest/resources | `manage_plugin operation=reload` explicitly stops transports, unloads code, loads and reattaches that provider. | Failure leaves code unloaded and capabilities withdrawn while hubs retain queued delivery; fix and retry. Do not promise automatic rollback to the old generation. |
| One channel connection or authorization | `manage_channel_endpoint(operation=restart)` rebuilds the connection without code reload. Use manage_channel_endpoint for enable/disable/attach/detach and the endpoint auth tool for credentials. | Inspect endpoint state, authorization, health and backlog. The recovery socket has a resident boundary. |
| MCP server configuration | Edit TOML/JSON under `plugins/mcp/`, then `rescan_mcp_servers`; use manage_mcp_server(operation=attach|detach) for configured server connections. | Rescan reconnects changed enabled server configurations and updates tool discovery. Use inspect_mcp_state for manager health, list_mcp_servers for discovery, and read_mcp_server(name=...) for one server's state. Editing manager implementation requires plugin reload. |
| LSP server configuration | Runtime overrides under `plugins/lsp/servers/`, then `rescan_lsp_servers`; prepare/doctor the target workspace. | Rescan updates config and invalidates changed sessions; workspace preparation/use starts the needed server. Templates have their own development skill. |
| Bunshin profile/family customization | Use `pal bunshin catalog`, `pal bunshin profile`, and `pal bunshin family` commands. `read_bunshin_catalog` remains the workflow-discovery tool. | Online operations reach the sidecar; offline mutation requires the stopped-host lease. Overrides affect future Tasks, not existing snapshots. Refresh validates catalog data, not Python implementation. |
| Core status and cache reminder | `observe_core` reports resident workload. Use `pal core cache-reminder show/configure` for cache-reminder state and settings; the optional `cache_reminder` plugin owns this feature. | Online configuration reaches the owner outside the conversation queue; disabling cancels the timer immediately. Other values apply at subsequent scheduling. Offline configuration reports on_start. |
| Search / browser settings | Use `pal web-search` for backend config/auth/enable/active changes. Browser extension development still uses manage_browser_extension. | Health/auth tools report current configuration and last request observations. Verify repaired connectivity with a subsequent request; do not treat persisted settings as proof of network success. |
| Memory provider and skills | Backend maintenance uses `pal memory` through the resident owner or offline migration; skills retain their live tools. `recall_memory(mem_ref=...)` reads an exact durable reference without waiting for indexing; use it for uncertain outcomes, not as mandatory verification of successful writes. Facts, preferences and experience belong to memory; reusable procedures belong to skills. | Declared built-in skills are owned by source and republished by the module; do not treat a database edit as a durable built-in override. |
| Host environment / OS service | Prepare the actual systemd/launchd/manual-service change and external restart instructions. | Daemon-reload alone does not replace a running process. Never stop, restart, kill, or schedule a delayed restart of Pal's own host from its active turn. |

### Upgrade host and plugin contracts together

Before changing a resident/shared interface, inventory its consumers in builtins,
installed community plugins and channel providers, including first-party packages
maintained in other repositories. Check imports inside methods as well as module
imports: a plugin can attach successfully and fail only on its first call.
Record the required host, plugin adapter and native wheel versions/interpreter;
check worker/helper requirements separately instead of assuming all components
share a version. Prepare and test the matching artifacts before activation.

Use the current public contracts described in `pal.plugin.development`. Update
consumers when an interface changes; do not restore removed private helpers,
guess capabilities with getattr, or add old-signature fallbacks. Host CI alone
does not establish that separately installed plugins work with the new host.

Execution dispatches a call to its admitted owner. For a single failing
plugin, compare its private state, sidecar PID, contract and tool receipt.
If several owners fail, inspect the shared Hub, native route publication
and matching installed SDK first. The Shell worker has its own lifecycle.
Updating it cannot refresh every provider. Compare worker requirements and
the host ABI before activating a package.
If the broken entrypoint also blocks repair tools, prepare an external recovery
handoff instead of repeatedly calling those tools. Offline package installation
requires the host to be stopped and its runtime lease available. Hand off the
coordinated stop/install/start to an external operator; never stop, kill, restart
or schedule a restart of Pal's own host from its active turn.

After activation, inspect load/cleanup errors and verify through the real host:
one affected tool, one unrelated module's read-only tool, and plugin status.
For an execution replacement, also exercise lifecycle/package admission in an
isolated runtime before release. Direct sidecar tests and successful discovery
alone do not exercise the shared call path. Report installed, loaded and verified
versions separately, and leave activation explicitly pending until observed.

### Publish new plugin tools and verify discovery

For a granted sidecar, rebuild the cold declaration and replace its
installed code and declaration as one package. For browser tools the
owner is `web_fetch`. Confirm a package install has not already activated
the change. Avoid replacing the same generation twice.
After updating the actual installed source, discover and call `manage_plugin operation=reload`
with `name="web_fetch"`; inspect load/cleanup errors and attached state, then
use `search_tools`, `man_tool`, and a representative `call_tool` to verify the
new alias and its input contract. Reload republishes the plugin's capabilities
to the host registry. Rescan, another attach of an attached instance, or a
sidecar-only restart does not publish changed Python capabilities.

If discovery still misses an alias, check the loaded source, manifest reload
coverage, matching capability node/action namespace and scope, and candidate
contract validation before proposing a host restart. Resident/shared contract
changes still require the external restart described above. Defer further
activation while Pal is busy; do not restart its host from the active turn.

Before activation, use `pal.plugin.development` for local registry preflight.
`search_terms` accepts unique lowercase ASCII whole words, not phrases or
underscored aliases; phrases belong in `search_intents`. A non-empty input
schema needs valid examples at registry compilation. Simple schemas can receive
generated examples; cross-field constraints often need explicit `examples`.

The maintenance and development manuals themselves are source-owned declarations
in `pal.skill.builtin_skills`. Update them alongside public interface changes.
For a manual-only change, update the installed source and reload the `skill`
plugin, whose reload coverage includes `pal.skill`; read the republished manual
to verify it. Database edits are not durable overrides. If the release also changes
resident contracts, include these manuals in that coordinated activation instead.

## Reuse Core's system observation bus

On Native, the resident forwards observations over Portal to the channel
or observer process. An endpoint handles on_runtime_state and on_core_event.
An observer uses the observer sidecar host and subscribes from start(scope).
The manifest lists topics for discovery. It cannot run callbacks by itself.
Treat runtime.snapshot as authoritative after attach or queue overflow.
Use emotion.renderers.v1 for show_emotion receivers. Test reload with a
real turn and verify one callback per event. See docs/pal_core_events.md.

The following MainContext and scope examples apply to legacy hosts only.

Pal already has `MainContext.core_event_bus`; `turn_event_bus` is a compatibility
alias for the same bus. For user-requested progress reactions, desktop/hardware
status, sleep indicators or failure displays, inspect this surface before adding
a new notification mechanism or modifying Core. Current channel presentation is
customizable provider behavior, not a fixed limitation of Pal.

Channel already forwards observations to `endpoint.on_core_event(topic, payload)`
and snapshots to `endpoint.on_runtime_state(state)`. A channel provider should use
these hooks without adding a second bus subscription. Independent status plugins
use `scope.subscribe_core_events(...)` in `start(scope)`. Both paths must enqueue
work for their own worker/event loop; never perform transport or hardware I/O in
a synchronous Core callback.

Topics include `turn.start/end`, `turn.tool_call_before/after`,
`turn.tool_call_failed`, `failure.started/finished`,
`failure.safe_mode_started/safe_mode_finished`, and `memory.sleep`.
Failure observations carry `subsystem/component`; `turn.end.status` distinguishes
`success`, `failed` and `interrupted`. A recoverable tool failure is not a failed
turn, and a successful turn is not proof that channel delivery succeeded.
Observations are best effort, not a durable completion or delivery protocol.

Read `docs/pal_core_events.md` and the matching channel/plugin manual for routing,
snapshots and lifecycle details. Plugin changes, including channel provider code,
use `manage_plugin operation=reload`. Confirm the loaded
runtime supports these hooks; adding/changing resident bus implementation still
requires an external host restart.

## Route to specialist manuals

Reuse an applicable manual already in context. If its ID is known and the manual
is missing, invoke `inject_skill` through `call_tool` with the ID as `name`.

- `pal.plugin.development` covers installed plugin updates, reload and verification,
  native provider registration, legacy build_plugin/start(scope), packaging and cleanup.
- `pal.channel.provider.development`: transport communication plus provider.toml,
  provider registration, matching channel_endpoints records, auth, ingress/replies,
  control interactions and endpoint/provider lifecycle. Implementing transport
  communication alone does not integrate a channel into Pal.
- `pal.llm.model_hook_endpoint.development`: exact-model hooks, endpoint metadata,
  isolated request tests and refresh handoff.
- `pal.lsp.template.development`: LSP template schema, configuration and workspace
  verification; this skill is available when its owning LSP module is mounted.
- `pal.remote.setup`: guide remote worker installation, SSH/RPC enrollment, target
  configuration, capability trimming and connection/session acceptance.

Use current tool guidance for surfaces without a dedicated skill. If a skill or
capability is unavailable, inspect its owning plugin and the current tool surface;
do not invent it or infer that all self-maintenance is forbidden. Keep explaining
from verified evidence and identify the specific missing capability. For custom
endpoint rows or fields without a dedicated CLI/tool, inspect the repository/schema,
prepare an exact scoped patch, and apply only within the user's authorization.
Do not rerun the whole setup wizard merely to work around a missing narrow setter.

## Verify and hand off

All configuration CLI commands support --json. Explicitly select --runtime-root.
Core and Bunshin choose live owners while the host lease is held, and direct owner
logic only while holding the stopped-host lease. An unavailable live owner or a
timeout is not permission to write behind it: inspect state before deciding on a
retry. CLI activation reports distinguish live application, on_start settings and
future_tasks catalog changes. Never use these CLIs to restart Pal's host.

For tool output, distinguish a captured snapshot from current state and a content
component from a complete result. Use returned files with rg/read_file for omitted
text; do not repeat side effects to recover output. Short statuses remain inline.
PDF normalization provides per-page text and images plus an index of original
page numbers and processing status; it does not create a duplicate flat text file. Check page processing status; import the indexed
image_file_path with import_artifact when that page's pixels are needed. A PDF
artifact_id alone does not mean any page image is attached.

For screenshot-based self-inspection, use the appropriate browser/desktop capability.
`capture_browser_screenshot` registers a current-conversation artifact and returns its
reference; reuse it without another `import_artifact`. If only a local file was
saved and registration is confirmed absent, follow the result's recovery to import
it. If registration is uncertain, reconcile with search_artifacts before importing;
if an error includes an artifact_id, inspect that artifact instead. The screenshot
source path is `artifact.local_cached_path`.
Core attaches the image inline when the active model supports vision and projection
limits allow it; otherwise the artifact remains available without inline pixels.
Import does not require vision support. A path or stored_artifact_id alone is not
pixel input. Inspect pixels only when the model request includes the inline image;
Attachment descriptions expose file paths; read_file/rg read text. When pixels cannot be inspected, discover an OCR or
image-analysis tool with search_tools if needed and verify its accepted input. OCR extracts text;
it does not establish full visual inspection. If no suitable tool exists, explain
the limitation and the concrete endpoint-switching steps. Missing vision support,
processing failure, size limits, or an expired reference must be reported rather
than treated as a successful visual check.

Review the final working-tree/staged diff, including new files, and exercise the
changed behavior with focused tests. Reuse passing checks unless later changes
invalidate them. For lifecycle work verify the actual loaded version/behavior and
reported errors, not just a successful compile or saved file. An uncertain mutation
result calls for state reconciliation before any retry.

Before a required user step, make changes durable and provide: the target runtime,
what is ready, the exact command or conversation action, expected result, and the
follow-up check. Full host restart always belongs to the user or external supervisor.
Explain how to reconnect afterwards; do not guess the service name or restart it
through a delayed shell job. Avoid installing into Pal's Python to satisfy private
plugin dependencies; use the package owner.

Report separately what was edited, what was validated, what the running instance
has loaded, and what remains pending. Do not claim that a written configuration is
already effective. Store repair lessons or procedures only through the appropriate
knowledge tools and authorization; live state is not durable truth.
"""

PAL_PLUGIN_DEVELOPMENT_MANUAL = """# Pal Plugin Development and Maintenance

Use this manual to update, diagnose, create or review a Pal plugin. It includes
the public contracts needed to develop one without access to the host source. If
the work requires changing a shared runtime contract, host configuration, or
host-wide policy, consult `pal.self.maintenance` for that part.

## Native event-only plugins

Package an observer with `plugin.toml`, a Python entrypoint for
`build_plugin(context)`, `sidecar.py` and `sidecar.json`. In sidecar.py call
`from pal.plugins.observer_sidecar import run` then `run(__file__)`.
Grant the bundle by ID in the host's providers map as a resident plugin.
It receives a private root. Subscribe in start(scope) with
scope.subscribe_core_events and defer cleanup through scope.defer.
subscribed_events documents the topics. Test initial runtime.snapshot,
turn.start, turn.end, resync and detach. Hardware and network work runs
on the plugin's own loop. An observer normally needs no ports. To publish
an emotion renderer, declare requires_ports = ["emotion:emotion"], list
"emotion" once in requires_plugins and grant emotion.renderers.v1 separately.
The observer interface has no Channel port. Keep _pal_native_resident out
of the process.

## Native tool provider

A device with post_events=origin.v1 sends asynchronous tool receipts on its
own Portal connection. Bind the opaque invocation origin. Keep the claim
until settlement and preserve each item's budget and acknowledgement.
Trusted notices use notice.v1. Workflow services require notice.v2 for
tagged memory proposals. Update both the descriptor and the process when
changing this interface. Supply a public summary for a card and keep
private tokens out of it. A confirmed delivery can enter the matching
conversation without waking the model. Public observations are a separate,
loss-tolerant subscription. See docs/native_sidecar_migration.md.

A community tool lives under `plugins/community/<id>/`. Its own process
serves `pal.sidecar.v1` over Portal. Execution routes admitted calls and
owns result publication. Plugin Hub owns attachment and replacement.
The language and implementation of an adapter stay private to its package.

### Design the contract and the two result streams

* **Contract — What can I do, and when should I use it?** Declare purpose,
  use_when, do_not_use_when, prerequisites and input schema at registration.
  Keep per-call state out of the description.
* **Body — What result did I get?** Return business output in `content`.
  JSON is fine when it is the requested data. Execution handles preview
  limits and snapshots. A simple successful write can return "Done".
* **Meta — What happened, and what can I do next?** Put short public status
  and recovery instructions in `meta`. Report `effect` and `retry` through
  their own fields so Execution can render them once. Leave meta empty
  when the result needs no explanation.

Only the body is clipped. Public guidance including actions has a 16 KiB
UTF-8 limit. On `tool_meta_limit`, check the original effect before retrying
and move bulky data to the body. Keep secrets and private diagnostics out
of both streams. Both consume model context.

Declare stable follow-ups with `next_tool_hints` where supported. Execution
and History show them on the first retained success of the source alias.
Include each new session ID, result-specific action or failure recovery
on the call that needs it, even after an earlier success.

### Runnable sidecar example

For a read-only example create `plugins/community/demo/plugin.toml` with

```toml
plugin_id = "demo"
module_id = "demo"
version = "1.0.0"
entrypoint = "demo"
lifecycle_protocol = "raii.v1"
enabled_by_default = true
requires_ports = []
requires_plugins = []
```

Every tool must explicitly declare is_parallel_safe, including inspection
tools. Use False unless concurrent calls with all opted-in tools, including
the same handler, are safe through final ACK. True requires shared lifecycle
access. Neither read-only status nor idempotence establishes this guarantee.
Regenerate sidecar.json before reload. Missing or conflicting declarations
are rejected during build or registration.

Put this in `sidecar.py` in the same directory.

```python
from pal.plugins.sidecar import Plugin, Result

service = Plugin("demo")


@service.tool(is_parallel_safe=False, alias="demo_status", canonical="demo.status",
              description="Read the local demo version.",
              use_when="Checking the installed demo.",
              do_not_use_when="Checking any other provider.",
              input_schema={"type": "object", "properties": {"section": {"type": "string"}},
                            "required": ["section"], "additionalProperties": False})
async def status(args):
    if args["section"] != "version":
        return Result("Unknown demo section.", "not_started", ok=False,
                      retry="correct_input", meta="Use section=version.")
    return Result("Demo version 1.", "none")


if __name__ == "__main__":
    service.run()
```

Generate `sidecar.json` from `sidecar.py --describe` using the matching
installed Python, the prefix's lib/pal-native on PYTHONPATH and a disposable
PAL_PLUGIN_STATE directory. Check the command status and parse the output
before packaging the three files together. Verify tool_result_api is 3 and
the ordered declaration matches --describe. Describe must be deterministic
and free of business effects. Builtins use scripts/render_plugin_contracts.py
and scripts/render_sidecar_declarations.py with --check for drift.

On an isolated root, merge the following grant into the installed
`config/native_tool_providers.json` while preserving the other entries.

```json
{"protocol":"pal.sidecar.v1","management":true,"providers":{"demo":{"residency":"on_demand","idle_timeout_seconds":60}}}
```

Use resident mode for continuous observations or schedules. Keep mutable
state under PAL_PLUGIN_STATE. Additional processes and files must retire
with their owner. A peer capability needs matching provides and consumes
plus a host link or on_request grant. Never open another owner's database,
borrow its runtime key or use inherited host credentials. Verify a missing
grant is refused and a stale peer cannot reach a replacement generation.
Use docs/native_sidecar_migration.md for sandbox and process contracts.

Start the candidate through its installed CLI on a private root. Verify
search_tools, man_tool and call_tool for demo_status. Try section=version,
a bad section and an extra field. Check detach, attach, reload, an idle
wake and an unrelated tool. Preserve the direct tool surface. Use
manage_plugin with operation="reload" to replace an idle generation under
the current grant. A new host grant needs an external restart.

`Plugin.tool` handlers return one Result per request. Report the actual
effect and a reason with a concrete next step for each failure. For an
unknown effect use reconcile_first or do_not_retry. Results may complete
out of order. Use Delivery(commit, abort, acknowledge) only for state tied
to publication. Keep pending work until its receipt. Never repeat an
uncertain side effect. The host checks the cold and live contracts.

The installed Shell extension has a specific exception. A preauthorized
remote bundle loads from the selected root's plugins/community/remote.
Its manifest, approved reload modules and packaged native_direct.json
must match the host contract. Change the implementation behind the frozen
surface and test detach, attach, reload and busy refusal in an isolated
root. Other community modules cannot claim these direct aliases.

### Adapter reference for legacy facets

The following is a registration fragment for an existing Python facet.
Use the runnable sidecar above for new packages. An adapter using
pal.plugins.tool_sidecar.ToolProcess must return a FacetToolSession with
compiled search_records for every tool and a close callback. Start it
inside its own sidecar.py with serve_plugin. The fragment alone is
suitable for an offline facet check. Never install an import path in the
resident or add a legacy modules list to a v1 plan.

Example `demo_native.py`:

```python
from pal.execution.native_tool_facet import FacetReceipt, FacetToolDescriptor, FacetToolOutcome
from pal.shared.tool_outcomes import EffectOutcome, RetryDirective

PAL_TOOL_FACET_API = 3

def register_native_tools(register, runtime_root, set_approval_policy):
    def describe(arguments, context):
        return FacetToolOutcome(ok=True, content="Demo is ready.")

    register(FacetToolDescriptor(
        is_parallel_safe=False, alias="demo_status", canonical="demo:status", domain="demo",
        provider_id="demo", mode="indirect", description="Read demo status.",
        input_schema={"type": "object", "properties": {}, "additionalProperties": False},
        next_tool_hints=(("demo_details", "Check the version of a ready demo."),),
    ), describe)

    def details(arguments, context):
        if arguments.get("section") != "version":
            return FacetToolOutcome(
                ok=False, content="Unknown demo section.",
                receipt=FacetReceipt("rejected", EffectOutcome.NOT_STARTED,
                                     RetryDirective.CORRECT_INPUT),
                model_metadata={"recovery": "Set section to version and try again."},
            )
        return FacetToolOutcome(ok=True, content="Demo version 1.")

    register(FacetToolDescriptor(
        is_parallel_safe=False, alias="demo_details", canonical="demo:details", domain="demo",
        provider_id="demo", mode="indirect", description="Read the version section.",
        input_schema={"type": "object", "properties": {"section": {"type": "string"}},
                      "required": ["section"], "additionalProperties": False},
    ), details)
```

Declare PAL_TOOL_FACET_API = 3 at module scope before registration.
Regenerate sidecar.json with the current SDK as above.
An incompatible optional provider remains detached and dependents pause.
Repair the package, reload it and verify a real receipt.
Return FacetToolOutcome directly or use async def and await on the facet loop.
Group stable next_tool_hints once when most successes share the same
follow-ups. Never list every possible branch. A completed shell command
without a session offers no session controls. A later live session can
offer a read action even after an earlier success. Each static pair gives
the target alias and when it helps. For a decorated provider, use
`ToolGuidance.next_tool_hints` with `NextToolHint(name=..., use_when=...)`.
Declare only the alias and condition, even for another plugin. Execution
derives the direct or call_tool signature from the mounted target on each
generation change. Unavailable or role-hidden targets are omitted.
Leave argument values to the model. Never append a metadata marker to content
or maintain a plugin-local seen set. Use a result-specific ToolAffordance
only when the actual result justifies a concrete action, such as reading a
returned session. These actions and failure recovery bypass success deduplication.

The channel already receives the tool name, success flag and elapsed
time for settled chat calls. To supply extra public facts on success,
set echo_tag on FacetToolDescriptor and return structured["echo"]
with that tag and a small public payload
object. Use structured["channel_event"] for an overriding update such as
a clear. Include only display-safe facts. Omit delivery targets, private
results and styling. The host handles delivery to the active chat.
Keep model-facing guidance in the normal tool result.

For an intact manual like inject_skill, declare context_purpose="prompt_context"
on FacetToolDescriptor at registration. Return a short receipt and put the
manual in FacetToolOutcome.contexts as FacetToolContext. The host publishes
these as user messages after the batch. Keep their combined UTF-8 text within
256 KiB per call or the entire injection fails. Ordinary tool previews default to 5,000 characters. Both Shell providers
use run_shell.max_output_chars (default 8,192, capped at 40,000). Each
background session keeps its own launch budget even in a batched notification.

For each failed call, give the public cause in content and an accurate FacetReceipt.
Put occurrence-specific instructions in model_metadata["recovery"] or provide a
usable ToolAffordance with a reason. The host folds recovery into the error after
clipping the output. Do not put failure instructions in ToolGuidance. If an effect
is uncertain, tell the model how to verify state before any retry. When no tool
can resolve the problem, say when to stop and what the user must check. Test the
failure with the suggested tool detached as well as attached.
If no action survives visibility and argument checks and recovery is empty,
the host reports `missing_failure_guidance`. Supply standalone recovery text
when the suggested tool is optional. Keep secrets out of every public field.

The removed run_async context key is unavailable. Delivery callbacks and
close may be coroutines. Finish each invocation with one result, including
when it reports a running session. Register synchronously in the mount callback. Use indirect mode for
discoverable tools. The resident owns validation, dispatch and receipts.
Retain authorization decorators and approval requirements for operations
with effects. Never install an unconditional approval callback.
Set consent="required" on FacetToolDescriptor for human approval before
dispatch. Use consent="on_request" only if the plugin must first prepare
an operation without effects. Import Prompt and Decision from
pal.execution.native_approval, await context["request_approval"] with
Prompt(exact_operation_text) for an open wait, or supply expiry_unix_seconds
as the second argument when the operation already has a deadline. Proceed
only on Decision.APPROVED. Revalidate the target, generation and exact
operation before issuing a short-lived grant. Never reuse a decision.
The channel owns delivery. A missing human route cannot grant consent.
Return
explicit failures and preserve effect certainty. Keep resources in a
FacetToolSession with close and any required delivery callbacks.
For built-in services inspect the installed service contract before
using register_service_native_tools or register_owned_native_tools.
Use publish_declarations for declared skills and generic tool context
for injected content. Never reach into the resident's internal objects.

Test against a private root with the actual launcher. Check search_tools,
man_tool and call_tool with alias demo_status and arguments {}. Confirm
bad inputs fail and the direct tool surface remains stable. Verify
withdrawal and reload only for providers that publish that lifecycle.
A new startup module needs an external restart. When porting a legacy
plugin, retain its business logic and sidecar, adapt the registration
boundary, and test cleanup, denied calls and in-flight work.

## Legacy Python plugin reference

The following host examples describe the legacy API. Reuse domain
contracts where supported and verify activation on the selected runtime.

## Update an installed plugin

Identify the plugin in the selected runtime root. Check its installed path,
version and attachment state. A source checkout may differ from the installed
copy. Preserve an intentionally disabled or detached plugin.

- For a packaged update, use `install_package` with the new `.palpkg`. Inspect
  preparation and activation in the result. If the job schedules a completion
  notice, await it. Use `inspect_package_status` if notification is unavailable
  or diagnostics are needed. Successful activation completes the reload.
- For edits to the installed files of an attached plugin, use
  `manage_plugin(name=..., operation="reload")`. Rescan with `rescan_plugins`
  first if manifest metadata changed. Built-in plugins and channel providers
  use this lifecycle too. Reconnecting a channel endpoint reuses its loaded code.
- Check cleanup and load errors, the resulting attachment state and a
  representative operation. For an execution extension, also exercise an
  unrelated read-only tool to verify the existing tool surface still works.

A plugin-provided memory backend follows the same update path. For changes to
shared host interfaces or a migration of persisted embeddings to a new model
or dimension, use `pal.self.maintenance` for the coordinated change.

## Goal

A Pal plugin is a sidecar extension that adds capabilities, prompt fragments, providers, event sources, event handlers, or control handlers without editing Pal core. Prefer a plugin when the requested feature is optional, detachable, hot-refreshable, or owned by a domain boundary outside core.

Do not make a plugin for behavior that belongs in the pinned runtime bus itself or the shared message contracts. Core, execution, llm, channel (including the socket entrypoint), identity, memory, control, and failure are resident; other feature modules are plugins. Core should stay a coordinator; plugins should own feature behavior.

## Community Plugin Layout

Put community plugins under the runtime root:

```text
<runtime_root>/plugins/community/<plugin_id>/
  plugin.toml
  runtime.py
  capabilities.py        # optional, but recommended for capability providers
  README.md              # optional human notes
```

Use a unique `plugin_id` and a stable `module_id` matching the returned handle.
Avoid reusing first-party IDs or any resident module name. Search domains group
tools; they do not make a duplicate plugin/module ID unique. PluginHost rejects
an occupied module ID before candidate startup. A reload creates a new generation
of the same owner; it is not a second registration under that name.

Minimal `plugin.toml`:

```toml
plugin_id = "demo_tools"
entrypoint = "runtime"
version = "0.1.0"
enabled_by_default = true
lifecycle_protocol = "raii.v1"
module_id = "demo_tools"
requires_plugins = []
requires_ports = []
```

Optional:

```toml
reload_modules = ["runtime", "capabilities"]
```

For community plugins, Pal clears modules loaded from the plugin directory during refresh. `reload_modules` is still useful when the plugin imports helper modules through stable names.

Declare consumed ports in `requires_ports` using their qualified names. For the
slash-command example below, use `requires_ports = ["core:control", "control:control"]`.
`requires_plugins` names plugin dependencies, not Python packages. Do not add
resident module names there; declare the resident ports the plugin consumes.

## System state observations

On legacy hosts use `scope.subscribe_core_events(topics, max_pending=128)` during `start(scope)`
for display/status plugins. Read `(topic, payload)` with `get(timeout=0.1)` in a
plugin-owned worker, handle `queue.Empty`, and register worker cleanup with
`scope.defer`. Publication activates the subscription; detach/reload closes it.
The first item (and overflow resync) is `runtime.snapshot`, with sleeping, active
turns, failures and safe_modes. Topics include `memory.sleep`,
`turn.tool_call_failed`, `failure.started/finished` and
`failure.safe_mode_started/safe_mode_finished`; module identity is in
`subsystem/component`. Do not require a turn ID or perform hardware I/O in a
synchronous Core bus callback. See `docs/pal_core_events.md` for the full contract.

## Packaging and private dependencies

Use `pal package build` with a project-local `package.toml` to build a `.palpkg`.
Declare `id`, `kind="plugin"`, `version`, `python="venv"`, and `host_files`
(the runtime manifest and host-side management/IPC files). The backend wheel
comes from the project's pyproject.toml; its Python dependencies belong only to
the package venv. Optional `hooks="install_hooks.py"` supplies check/prepare/verify
functions returning a JSON object with boolean `ok`. Check must work before the
backend is installed. Prepare/verify use its private interpreter.

Use indirect `install_package` to install and activate a local package in a running Pal.
It briefly waits for completion. For longer jobs, a scheduled completion event wakes Pal to continue the
initiating task when idle; do not poll. If notification is unavailable, use
`inspect_package_status` with the job_id and bounded wait_ms. Inspect actual activation
state before deciding whether further work is needed. CLI installation
is offline and cannot replace files while that runtime is running. Do not repeat
attach/reload if the installation already activated the requested generation. Use `prepare_package` to retry dependency
preparation. Do not manually pip-install plugin dependencies into Pal's Python.

`PluginBuildContext.environment` supplies `python_executable` and `child_env()`
for the plugin's existing sidecar manager. Use both when spawning the backend;
do not resolve the Python symlink or inject its site-packages into Pal's sys.path.
The host-side adapter imports only Pal's existing APIs/dependencies. Sidecar
resources remain owned by the existing start(scope)/cleanup lifecycle.
Adapters with no extra Python backend can declare `python="host"`; this mode
never installs Python dependencies. Builtin modules keep their current packaging.

## Tool discovery ownership

Declare `ToolGuidance.search_domain` when an operation's owner differs from its
implementation module. Use one short lowercase domain per operation bucket,
such as `shell` for command/session tools and `remote` for host lifecycle tools.
`search_domain_aliases` can provide abbreviations or full names for that same
bucket; never claim a different owner's domain. Conflicting aliases reject the
candidate registry generation. A short `search_domain_description` explains the
bucket in the current system tool policy. Add reviewed action words and user
intent phrases through `search_terms` and `search_intents` on each tool; keep
purpose, use_when and do_not_use_when accurate about targets and effects.
Every action needs a matching capability node for its namespace and scope;
compile the provider to verify that all intended aliases are actually published.

`search_terms`, `search_objects`, and `search_scope_terms` contain unique tokens
matching `[a-z][a-z0-9]*`: for example `("drag", "fetch")`. Do not put
`"drag target"`, `"drag_browser_target"`, uppercase words, or Chinese in these
fields. Put multiword or Chinese intent phrases in `search_intents`, for example
`("drag a browser target", "move a browser element")`. It allows at most eight unique
nonempty phrases, each up to 160 characters. Domain aliases have their own
separator rules; do not apply those rules to `search_terms`.

## Runtime Entrypoint

The entrypoint module must expose `build_plugin`. Pal calls it by name-aware dependency injection. Supported argument names include:

- `context`: a `PluginBuildContext` containing `runtime_root`, `services`, and `plugin_dir`.
- `runtime_root`: the Pal runtime root path.
- `plugin_dir`: this plugin directory.
- any service name present in the plugin host service map, such as `memory_service` or `runtime_db_path`.

Example `runtime.py`:

```python
from dataclasses import dataclass

from pal.core.module_registry import MODULE_TIER_DETACHABLE, ModuleHandle
from pal.plugins.contracts import PluginBuildContext
from capabilities import DemoProvider


@dataclass
class DemoPluginBundle:
    plugin_id: str = "demo_tools"
    version: str = "0.1.0"

    def start(self, scope):
        provider = DemoProvider()
        handle = ModuleHandle(
            module_id="demo_tools",
            tier=MODULE_TIER_DETACHABLE,
            detachable=True,
            introspection_provider=provider,
        )
        # Resource acquisition belongs here. Register cleanup immediately so
        # rollback and detach both release it in reverse order.
        # scope.defer(resource.close)
        return handle


def build_plugin(context: PluginBuildContext):
    return DemoPluginBundle()
```

Return exactly one fresh `ModuleHandle` from `start(scope)`. PluginHost claims
the name and publishes its contributions after startup succeeds. Do not expose
the removed plugin `register_with_core` lifecycle or mutate the live registries.
If a helper stages a handle with `scope.context.register_module(handle)`, return
that exact object; staging does not publish it. Register acquired resources with
`scope.defer` immediately, so failure before returning the handle can clean up.

Use typed public port keys and `scope.context.port_registry.observe(KEY)` for
dependencies whose generations can change. Retain the reference and resolve
`.current` when starting an operation; do not cache a provider forever or probe
its private fields to detect replacement. Publish owned ports through
`ModuleHandle.ports` and declare typed contracts in `port_contracts`.

## Capability Provider

Expose operations by combining `@capability_node` on the provider class and `@capability_action` on methods. Use `CapabilityCall` for operation calls and return `CapabilityResult` with non-empty `llm_text`.

Example `capabilities.py`:

```python
from dataclasses import dataclass

from pal.execution.contracts import CapabilityCall, CapabilityResult
from pal.execution.tool_facade import StrictToolModel, ToolGuidance
from pal.execution.tool_semantics import INDIRECT_NONE
from pal.shared import OPERATION_NAMESPACE, RuntimeStatus, capability_action, capability_node


class EchoInput(StrictToolModel):
    message: str


@capability_node(
    namespace=OPERATION_NAMESPACE,
    scope="module",
    kind="module",
    source="plugin:demo_tools",
    target_kind="module",
)
@dataclass
class DemoProvider:
    module_id: str = "demo_tools"

    @capability_action(
        namespace=OPERATION_NAMESPACE,
        scope="module",
        family="demo",
        action_name="echo",
        guidance=ToolGuidance(
            purpose="Echo a short message back. Demo/test capability.",
            use_when="Testing capability routing or verifying the skill module is responsive.",
            do_not_use_when="Any real task — this is a demo tool only.",
        ),
        InputModel=EchoInput,
        aliases=("demo_echo",),
        examples=({"message": "hello"},),
        execution=INDIRECT_NONE(is_parallel_safe=False),
    )
    def echo(self, call: CapabilityCall) -> CapabilityResult:
        message = str(call.args.get("message") or "")
        return CapabilityResult(
            status=RuntimeStatus.OK,
            text=message,
            structured={"message": message},
            llm_text=f"Echo: {message}",
        )
```

The capability must declare exactly one public alias. Discover that alias with `search_tools` instead of guessing.

### Input examples and local contract preflight

Registry compilation requires at least one valid example for an InputModel with
schema properties, and validates every example with `model_validate(strict=True)`.
When `@capability_action` omits `examples`, the provider compiler generates a
placeholder from the schema's required properties. This works for simple inputs
such as EchoInput, but can fail for cross-field validators or mutually exclusive
modes. Supply explicit `examples=({...},)` satisfying the complete input contract
in those cases. A model with only optional fields can still need an explicit
example if its validator rejects the generated empty object. Empty input schemas
do not require an example. Generated placeholders validate the schema; they are
not published as task examples in the tool description.

Before starting a sidecar or reloading the live plugin, follow
`tests/test_plugin_skill_example.py`: construct a provider with isolated/fake
dependencies, call `compile_provider_subtree`, and mount it in an isolated
`ExecutionRuntime` to exercise registry validation. Check that every intended
alias was published, make a representative call, and shut down the runtime in
`finally`. Compilation alone does not exercise all registry checks. Run
`python -m pytest -q tests/test_plugin_skill_example.py tests/test_tool_guidance.py`
for the documented example and common contracts, alongside the plugin's own
tests. Fix example/guidance failures before live activation.

## Registering Other Surfaces

`ModuleHandle` is the plugin's contract with core:

- `introspection_provider`: capability provider.
- `prompt_fragment_providers`: prompt fragments owned by this module.
- `event_sources`: event sources owned by this module.
- `event_handlers`: event handlers keyed by event kind.
- `control_action_handlers`: map action kinds to `ControlActionSpec` values,
  imported from `pal.core.control_action_registry`, not bare functions.
- `control_commands`: immutable tuple of `ControlCommandSpec` declarations.
  PluginHost validates the complete name/alias set, owns registration through
  rollback and detach, and refreshes channel command menus. Use
  `show_in_panel=True` with a description for public commands. Do not register
  plugin commands imperatively or hand-write unregister callbacks.
- `provider_refs`: Execution infrastructure references named `<module_id>:<local_name>`;
  declare the corresponding `ports['provider:<qualified_name>']` binding. L3 providers
  register with Memory and use managed generation swap for backend changes.
- `ports`: internal service ports exposed as `<module_id>:<port_name>`.
- `control_interactions`: `ControlInteractionSpec` declarations for button/input parsing.
- `timer_scope`: a scope from `CORE_CONTROL.open_timer_scope()`; Core schedules
  events while the plugin owns deadline parsing and feature behavior.
- `configuration_handlers`: module-owned configuration RPC handlers.
- `channel_extension`: a `ChannelExtension` from `pal.channel.plugin`; declare
  `[channel] endpoint_types` and require `channel:provider_manager`.
- `execution_extension`: replacement of the shared execution implementation;
  use the host-owned installation lifecycle, never patch Core's runtime fields.
- `cleanup_callbacks`: cleanup functions called on detach.

Keep each surface owned by the plugin's `module_id` so detach can withdraw the full subtree.

Event-source IDs must be nonempty and unique among live registrations. Qualify
them with the owner and local purpose; even re-registering the same source object
is rejected. Withdrawal belongs to the original handle/source instance, never
just its name. Let PluginHost own registration rollback and cleanup retries;
an old cleanup must not remove its replacement. See `docs/module_registration.md`.

### Local slash commands and replies

Control parses input and routes actions. The owning module executes the action;
Core provides queries, delivery and coordination. A local command needs no LLM
turn. This helper can be called from `start(scope)` instead of the echo example's
handle construction; it also keeps that example's capability provider:

```python
from pal.control.contracts import ControlAction, ControlCommandSpec
from pal.control.runtime_contracts import CORE_CONTROL
from pal.core.control_action_registry import ControlActionSpec
from pal.core.module_registry import MODULE_TIER_DETACHABLE, ModuleHandle


def build_command_handle(scope, provider):
    controls = scope.context.port_registry.observe(CORE_CONTROL)

    def parse(invocation):
        return ControlAction(action_kind="demo_tools_ping", target_scope="demo_tools",
                             route=invocation.route)

    async def execute(action):
        await controls.current.reply(action, "Demo plugin is ready.")

    return ModuleHandle(
        module_id="demo_tools", tier=MODULE_TIER_DETACHABLE, detachable=True,
        introspection_provider=provider,
        control_commands=(ControlCommandSpec(
            name="demo_ping", handler=parse, description="Check the demo plugin",
            show_in_panel=True,
        ),),
        control_action_handlers={"demo_tools_ping": ControlActionSpec(execute)},
    )
```

Action handlers are async, return `None`, and send replies through `CORE_CONTROL`.
The parser only constructs the action; put real work in the handler. Preserve
the invocation route and use the module ID as `target_scope`. PluginHost publishes
commands/actions together and withdraws them on detach; do not register commands
imperatively or add a Core branch for their names.

Execution semantics use `LifecycleAccess` from `pal.execution.tool_facade`.
Select the matching `pal.execution.tool_semantics` declaration for each tool;
the registry record exposes `record.execution.lifecycle_access`. Do not import
removed `_is_package_job_tool` or `_is_plugin_lifecycle_tool` from execution.runtime
or infer locking from an alias. `SHARED` is ordinary admission, `EXCLUSIVE` is
lifecycle mutation, and `OWNER_MANAGED` leaves admission to the declared owner.
ControlActionSpec carries the same explicit policy. Do not use OWNER_MANAGED to
bypass the lifecycle gate for an ordinary handler.

Timers and ordinary event callbacks check their exact registration on entry;
queued callbacks for an unloaded generation are ignored. A callback already
executing can continue across await after unload. This is not a resource lease.
Background turns must pass their owning ModuleHandle to
`CORE_CONTROL.start_background_turn`; active work retains that generation and
blocks its unload until finished or interrupted. Cleanup must release owned
workers and resources, including partial-startup failures.

## Lifecycle and Hot Refresh

Attach, detach, and reattach must be clean:

1. Build a fresh bundle through `build_plugin`.
2. Return a `ModuleHandle` whose module ID is stable.
3. Let core/plugin host publish and withdraw capabilities; do not manually mutate the compiled index.
4. Put external resources in `cleanup_callbacks` or provider `detach` methods.
5. After code changes, call `manage_plugin operation=reload` to reload the enabled plugin in one operation. Rescan first if manifest metadata changed. Use `manage_plugin operation=detach` to take it offline; `manage_plugin operation=attach` loads it without replacing an already attached instance.

Useful operations:

- `rescan_plugins`: discover plugin manifests.
- `manage_plugin operation=attach`: load a plugin, preserving an already attached instance.
- `manage_plugin operation=reload`: unload and reload an enabled plugin and restore affected dependents.
- `manage_plugin operation=detach`: temporarily detach a plugin.
- `manage_plugin operation=disable`: persistently disable startup and detach, including builtins.
- `uninstall_plugin`: remove a community installation through a package job; retain data by default. Await a scheduled completion notice; use `inspect_package_status` if notification is unavailable or cleanup diagnostics are needed. Explicit purge requires declared `[uninstall] data_paths`; builtins and providers are not supported.
- `manage_plugin operation=enable`: enable and attach a disabled plugin.
- `search_tools`: find capabilities after attach.
- `call_tool`: call a capability by discovered name.

New aliases in an existing plugin appear after successful `manage_plugin operation=reload`;
builtin plugins follow the same path. For `web_fetch`, reload the plugin named
`web_fetch`, then search for the intended operation, read its current schema with
`man_tool`, and call its discovered alias. The host publishes the replacement
subtree; a sidecar-only action or restart cannot refresh the host registry.
Inspect scan/load errors, actual installed source, and manifest `reload_modules`
if the alias is absent. Do not infer that the host requires a restart merely
because an alias is missing. Changes to resident dependencies need that separate
activation path; coordinate activation when Pal is idle.

### Browser sidecar action verification

For isolated integration checks, use the existing
`pal.web_fetch.browser_service.BrowserServiceManager.execute` API rather than
scraping `/proc` for ports/tokens or rebuilding an authenticated HTTP client.
Construct the manager with a separate test runtime root, pass a stable
`browser_session_key` for the test lifetime, an `action`, `args`, and bounded
`timeout_ms`, and call `stop_sync()` in `finally`. Prepare browser dependencies
for that test runtime before executing real browser actions. The manager starts
and owns its own sidecar; it does not attach to a live plugin's sidecar. Never
point a second test manager at the live runtime to inspect its browser sessions.

For unit checks, follow `tests/test_browser_action_recovery.py` and
`tests/test_browser_cli_plugin.py` to exercise the worker with mocked CLI calls.
Verify the real host discovery/call path separately after plugin reload. Direct
manager calls test the sidecar action, not publication, tool input validation,
execution policy, or receiver-side output handling.

## Safety and Product Rules

- Do not ask the user to do work Pal can do with existing capabilities.
- Do not bypass approval, access, identity, or constitutional boundaries.
- Keep destructive changes, credentials, public network changes, and persistent system changes within explicit user authorization and execution-time capability policy. Continue within existing authorization without requesting the same approval again.
- Keep large outputs in files or artifacts. Return short summaries and file paths.
- Prefer structured APIs over fragile string scraping.
- Keep plugin state in plugin-owned storage or the runtime root, not in Pal core globals.
- Use stable, minimal capability schemas. A small predictable tool beats a broad ambiguous one.
- Treat hardware, local devices, OS services, subprocesses, and network listeners as high-risk side effects. They must be behind explicit capability actions, admission checks, and approval policy when appropriate.
- `build_plugin` must not start unmanaged background work, touch hardware, mutate secrets, or perform irreversible I/O. It should construct providers and register lifecycle-owned resources only.
- Any sidecar, device handle, watcher, thread, task, or subprocess must be owned by the plugin lifecycle and stopped through `cleanup_callbacks` or provider detach. Detach must leave no live worker behind.
- Never leak credentials, raw device identifiers, tokens, private paths, or full hardware state into introspection. Expose minimal health/status fields and structured errors.

## Verification Checklist

Before calling the plugin done:

1. `rescan_plugins` sees the manifest with no scan errors.
2. `manage_plugin operation=attach` returns ok and the plugin record is attached.
3. `search_tools` finds the new capability or prompt/source surface.
4. A representative capability call returns structured data and useful `llm_text`.
5. Detach removes the capability from discovery.
6. Attach again creates a fresh instance and restores the capability.
7. The plugin does not require the user to run commands manually unless approval or credentials are genuinely needed.
8. Commands execute and reply through Core, then disappear on detach; failed
   startup/cleanup cannot withdraw another generation's contributions.
9. Test against the intended installed host and native dependencies. If replacing
   execution, verify unrelated module calls and lifecycle/package admission too.
   Follow `pal.self.maintenance` for a coordinated resident-interface upgrade.
"""


PAL_LLM_MODEL_HOOK_ENDPOINT_DEVELOPMENT_MANUAL = """# Pal LLM Model Hook and Endpoint Development

Use this skill when Pal needs to add, review, repair, or explain an LLM endpoint or exact-model request hook.

## Boundary

Wire rendering belongs to Pal's three built-in shape codecs. A hook may tune one exact model; it must not select transports, providers, credentials, or endpoints.

The production refresh/load step is user-controlled. Prepare files and isolated tests without switching the active endpoint unless the user asks.

## Runtime Hook Location

Put runtime-root model-hook source under:

```text
<runtime_root>/llm/models/
```

Supported layouts:

```text
<runtime_root>/llm/models/my_exact_model.py
```

Each module exports a `MODEL_HOOK` for one exact `model_id`:

```python
from pal.llm import ModelHook

MODEL_HOOK = ModelHook(
    model_id="my-exact-model",
    developer_instructions=("Follow this model-specific instruction.",),
)
```

## Hook Contract

Keep hooks small and deterministic. They may add developer instructions or use `adjust_messages(messages)` and `adjust_tools(tools)` to replace only those immutable IR tuples. Exact `model_id` equality is the only match rule. Generation policy, endpoint, provider, credential, wire shape, routing metadata, and every other request field are read-only. Hooks must not perform network calls, read secrets, or mutate databases.

## Endpoint Row

Create or update endpoint metadata only after checking the existing endpoint list. Required fields include:

- `endpoint_id`: derived as `{provider}-{model_id}`, such as `my_provider-gpt-5`.
- `provider`: lowercase access-route ID, also used for credentials and telemetry; never chooses the wire codec.
- `model_id`: exact model identifier used by model-hook lookup.
- `wire_shape` accepts `openai_completion`, `openai_response`, `anthropic_messages`, or `gemini_interactions`.
- Gemini Interactions uses the Google API base URL ending in `/v1beta`. On this shape and on Responses WebSocket endpoints, `--continuation-mode full` forces complete local replay.
- `base_url`: provider base URL, without credentials.
- `auth_kind`: `api_key_ref`, `oauth`, or `local_provider_auth`.
- `credential_ref`: secret reference such as `my_provider:api-key`; never store the key in the model hook.
- capability flags: `supports_tools`, `supports_streaming`, `supports_vision`, and optional `capabilities_blob`.
- models that reject ordinary sampling controls declare them in `capabilities_blob.unsupported_request_parameters`; codecs omit those fields without changing Core policy.
- `thinking_levels_blob` and `default_thinking_level`: explicit endpoint-supported enum values.

## Official GPT-6 Astra Profile

Prepare Astra without activating it:

```text
pal llm add --provider openai --model-id gpt-6-astra --api-key-env OPENAI_API_KEY --no-enabled
```

The exact-model preset uses OpenAI Responses, the official 1,050,000-token context and 128,000-token output limits, vision/tool/stream support, reasoning levels `low`, `medium`, `high`, `xhigh`, and `max`, and omits unsupported `temperature`, `top_p`, and `top_logprobs` request parameters. Keep the endpoint disabled until API access and credentials are available; enabling or selecting it remains an explicit operator action.

OpenRouter exposes the same model as `openai/gpt-6-astra`. Configure that exact model id with the OpenRouter base URL and credential; Pal applies the same Responses and unsupported-parameter profile. OpenRouter advertises the full 1,050,000-token context, while a deployment may deliberately cap it at 272,000 tokens to avoid the higher long-context pricing tier.

For endpoint configuration, use `pal llm list --all --json`, `pal llm add --provider PROVIDER --model-id MODEL --replace`, and `pal llm delete ENDPOINT` with the verified `--runtime-root`. Add without --replace creates a new endpoint; replace preserves omitted fields. Use --store-api-key for secure user input or --api-key-stdin for authorized secret input, never secrets in argv. Use --enabled/--no-enabled and --set-active only as requested. Compatible CLI writes require `/refresh_llm_endpoint` to refresh a running instance; identity migration and replay-incompatible replacement are offline operations. For a field the CLI cannot express, inspect the current repository/schema and prepare a scoped patch. Existing explicit authorization covers its agreed actions; ask only for uncovered database or credential changes.

## Verification Workflow

Before asking the user to refresh:

1. Inspect `pal.llm.model_hooks.ModelHook` and the endpoint row.
2. Write the exact-model hook under the runtime-root model directory.
3. Compile it with `python -m py_compile <hook_file>`.
4. Load it through `ModelHookRegistry` in an isolated test.
5. Build a representative `LLMRequestIR` and assert only messages or tool definitions change.
6. Confirm routing, provider, credential, and wire shape cannot change.
7. Verify endpoint CLI changes against a temporary database, or review the exact patch for fields without CLI support.
8. Do not switch the active endpoint during development unless the user requested that switch.

## Handoff

When the model hook and endpoint are ready, report:

- hook file path, exact model ID, and endpoint ID
- tests or smoke checks run
- endpoint/database/secret changes made or still pending
- any load errors found in isolated checks
- whether the running endpoint was switched/refreshed, with its confirmed result or pending user step

If the user has not asked for a refresh, hand off with: "Please run `/refresh_llm_endpoint` when you want to load the verified endpoint and model hook." If the user explicitly asks you to refresh, use the normal LLM refresh path and report model-hook load errors.
"""


PAL_CHANNEL_PROVIDER_DEVELOPMENT_MANUAL = """# Pal Channel Provider Development

## Native physical provider

On pal-native, install the package under channel/providers/<provider_id>.
The provider.toml needs matching provider_id, version and enabled fields,
plus the following declaration with the actual endpoint types.

```toml
[native_physical]
module = "pal.channel.native_installed_provider"
endpoint_types = ["example_channel"]
```

Add channel_host.py beside provider.toml with this entrypoint.

```python
from pal.channel.sidecar import run

if __name__ == "__main__":
    run("example_channel", __file__)
```

The matching sidecar.json must use the same provider ID.

```json
{"protocol":"pal.sidecar.v1","provider":"example_channel","tools":[],"continuous":true,"observations":true}
```

For a composite device, instantiate pal.channel.sidecar.Channel once,
register indirect tools on that object, then call its run method. Regenerate
sidecar.json with --describe and request tools=true in the matching host
channels grant before activation. Use one manage_plugin reload for a code
change with the same contract. Check that all endpoint tickets and the tool
share a single process. Never start a tool-only copy of the channel.

Keep the channel resident. Its private root is sidecars/channel.example_channel.
The host projects endpoint configuration and authorizes each peer service.
Keep pairing, remote credentials and SDK lifetimes inside this provider.
A Telegram-style file handoff requires an explicit artifact.ingest.v1
grant as well as the matching consumes declaration. Never open pal.sqlite3
to discover the resident's endpoints.

Supply native_physical.py with native_registration() returning a
PhysicalRegistration for that identity, version, endpoint types and
provider factory. Keep imports package-relative. Own credentials, pairing,
SDK polling, presentation and delivery acknowledgements inside the
provider. Hand human input and a scoped reply handle to the channel
boundary. Never promote channel metadata to model content or grant model
output human slash authority. Verify startup, delivery, withdrawal and
cleanup on a private endpoint before enabling the real channel. See
providers/telegram/native_physical.py for a working contribution.
The legacy builder described below alone cannot register a native channel.

For optional progress implement async def render_tool_echo(self, handle,
frame) on the physical provider. Send only to the supplied handle. Use
pal.channel.tool_echo.render_tool_echo(frame) for the shared display or
subclass BaseToolRenderer locally and call its render(frame). Override
render_tool(self, echo) by echo.tool_name. Return a ChannelMessage for
a custom view, None to ignore or super().render_tool(echo) for defaults.
Keep ordinary run_shell notifications quiet. Only trusted, transient
workspaces should declare supports_tool_activity = True. Pair started and
finished by response handle and activity.id. A started frame has ok=None.
Clear on terminal even if a frame was dropped. Commands and diffs may
contain secrets. Never dump arbitrary payloads. Slow sends must yield
to the provider loop. Use the regular reply path for required delivery.
Verify an edit and a clear in the original thread, plus a slow or failing
render while the final answer arrives. No style registration is needed.

## Legacy Python provider reference


Use this skill when Pal needs to add, review, repair, or explain a channel integration, channel endpoint, or runtime-root channel provider.

## Boundary

Channel providers are plugins managed by PluginHost. The resident channel runtime
keeps endpoint hubs, delivery buffers and the recovery socket; plugin generations
own provider code and transports. Use the ordinary plugin lifecycle tools for
loading, disabling and reloading providers, and channel tools for endpoint
connections and communication.

New providers use ordinary `.palpkg` plugin packages. Existing `kind="provider"`
packages and provider wheels remain supported through the legacy manifest adapter.
Private dependencies stay in the package environment, outside Pal's Python environment.

Keep these boundaries:

- `channel_kind` is a persisted endpoint type discriminator used by `channel_endpoints`; it should not become the LLM-facing abstraction.
- `ChannelEndpointProviderManager` maps endpoint type keys to providers and dispatches attach, detach, restart, inspect, auth, backlog, and health by endpoint id.
- The provider decides how attach/detach/restart/introspection work for its channel.
- Endpoint implementations normalize ingress, send replies, report auth/health/backlog, and render any channel-specific interactions.
- Do not put channel transport logic in `core`, `control`, `llm`, or `memory`.

## Runtime Provider Location

New channel plugins live under `<runtime_root>/plugins/community/<plugin_id>/`.
Declare the normal plugin entrypoint and lifecycle plus:

```toml
[channel]
endpoint_types = ["demo_chat"]
```

Use `requires_ports = ["channel:provider_manager"]` in the plugin manifest.
The normal `build_plugin(context)` factory returns an object whose `start(scope)`
returns a `ModuleHandle(channel_extension=ChannelExtension(provider=provider), ...)`.
Import `ChannelExtension` from `pal.channel.plugin`. The provider id equals the
plugin id, and its endpoint types must match the manifest. PluginHost owns cleanup.

Legacy runtime-root channel providers remain supported in place under:

```text
<runtime_root>/channel/providers/<provider_id>/
  provider.toml
  runtime.py
  README.md        # optional
```

The provider directory is loaded as a Python package through `importlib`, so
helper modules should normally use relative imports.

Provider-owned mutable state belongs under:

```text
<runtime_root>/data/channel/<endpoint_id>/
```

Use `context.endpoint_data_root(record.endpoint_id)` to derive it. Keep only the
thin endpoint registration, lifecycle projection, binding key, and management
metadata in Pal's central channel repository. Native callback maps, sidecar
sockets, checkpoints, and other provider-private state stay in the provider's
endpoint data directory.

Legacy `provider.toml` (existing packages):

```toml
provider_id = "demo_chat"
entrypoint = "runtime.py"
version = "0.1.0"
enabled = true

reload_modules = ["runtime"]
```

`provider_id` must be stable and unique. `entrypoint` must point to a Python file inside the provider directory. `enabled = false` initializes the plugin as disabled; subsequent enable/disable uses plugin settings. `reload_modules` is retained for diagnostics; endpoint restart does not evict provider modules.

## Provider Entrypoint

The entrypoint should expose `build_channel_provider`. Pal calls it with name-aware injection. Useful argument names are:

- `context`: `ChannelProviderBuildContext`
- `manager`: the `ChannelEndpointProviderManager`
- `runtime_root`: the Pal runtime root
- `provider_dir`: this provider directory
- `manifest`: the parsed `RuntimeChannelProviderManifest`

Minimal `runtime.py` using `FactoryChannelProvider`:

```python
from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
from typing import Any

from pal.channel import ChannelEndpointQueueBase, EndpointConfig, FactoryChannelProvider
from pal.channel.models import ChannelEndpointModel


class DemoChatEndpoint(ChannelEndpointQueueBase):
    def normalize_raw(self, payload: Any) -> dict[str, Any]:
        if isinstance(payload, dict):
            return {"text": str(payload.get("text") or "")}
        return {"text": str(payload)}

    def send_reply(self, response_handle, text: str) -> None:
        # Replace this with the transport send path for the channel.
        _ = response_handle, text

    def inspect_health(self) -> dict[str, Any]:
        return {
            "healthy": True,
            "channel_kind": self.endpoint.channel_kind,
            "endpoint_id": self.endpoint.endpoint_id,
        }

    def inspect_auth_state(self) -> dict[str, Any]:
        return {
            "authorized": bool(self.paired),
            "endpoint_id": self.endpoint.endpoint_id,
        }


@dataclass(frozen=True)
class DemoChatEndpointFactory:
    channel_kind: str = "demo_chat"
    reload_modules: tuple[str, ...] = ("runtime",)

    def create(self, record: ChannelEndpointModel, *, runtime_root: Path):
        _ = runtime_root
        endpoint = DemoChatEndpoint(
            endpoint=EndpointConfig(
                endpoint_id=record.endpoint_id,
                channel_kind=record.channel_kind,
                binding_key=record.binding_key,
                send_policy=dict(record.send_policy_blob or {}),
            )
        )
        endpoint.enabled = bool(record.enabled)
        endpoint.attached = record.detached_at is None
        endpoint.paired = bool((record.binding_metadata or {}).get("paired", False))
        return endpoint


def build_channel_provider(context):
    factory = DemoChatEndpointFactory()
    return FactoryChannelProvider(
        provider_id=context.manifest.provider_id,
        endpoint_types=(factory.channel_kind,),
        factory=factory,
        reload_modules=factory.reload_modules,
    )
```

Use a custom `ChannelProvider` implementation instead of `FactoryChannelProvider` when the channel needs provider-owned attach/detach semantics, external sidecars, multi-step auth, pairing flows, or nonstandard introspection.

## Endpoint Row

The provider only handles endpoint types it declares in `endpoint_types`. A usable endpoint still needs a `channel_endpoints` row:

- `endpoint_id`: stable unique id, such as `demo_chat_main`.
- `channel_kind`: endpoint type key, such as `demo_chat`; this must match the provider's endpoint type.
- `binding_key`: channel-specific target, path, chat id, workspace id, or account binding.
- `enabled`: true when Pal should hydrate the endpoint.
- `binding_metadata`: channel-owned structured metadata; do not store raw secrets unless the existing channel explicitly does so.
- `send_policy_blob`: optional delivery/chunking policy.

There is no generic `pal channel add` CLI. If no current endpoint-management capability covers the row, inspect the repository/schema and prepare an exact scoped patch. Apply it within existing explicit authorization; ask only if that production change is not covered. Do not rerun the entire setup wizard for one custom endpoint row.

## Core observations for channel feedback

Channel subscribes to Core's existing bus and invokes optional endpoint hooks:

- `on_core_event(topic, payload)` receives transient system observations.
- `on_runtime_state(state)` receives current sleeping, turns, failures and
  safe_modes state, including the snapshot supplied when the endpoint is ready.

Implement these hooks on the endpoint; do not subscribe the provider to the bus
again. They run synchronously and must only enqueue work onto the provider's own
worker/event loop. Detach/reload must stop the worker and release its queue.
Do not persist observations into normal chat history or replay transient reactions
as durable messages. Socket providers can use `is_ephemeral_frame(frame)` to keep
observation frames outside delivery ACK/replay. See `docs/pal_core_events.md`.

For example, Telegram message feedback can show an accepted/processing reaction
from its ingress path, then use `turn.start` and `turn.end` to track processing.
`turn.start` means processing started, not merely that a message was received.
Filter broadcast turn events by this endpoint's `endpoint_id` and associate the
`turn_id` and routing fields with the original inbound message. Do not assume all
broadcasts belong to the current chat, or that `reply_target` always contains an
original message ID. Keep the necessary association in the provider.

Map `turn.end.status` (`success`, `failed`, `interrupted`) according to the user's
chosen presentation. Do not mark the whole message failed on
`turn.tool_call_failed`: Pal may recover and finish successfully. A successful
turn does not guarantee transport delivery; use the existing delivery lifecycle
if the reaction is meant to certify that the reply was delivered. The bus is
best effort and must not become the source of truth for durable acknowledgments.
Use `subsystem/component` for module labels on failure displays; failure events
may have no turn or chat route. Presentation choices belong to the provider.

## Interactions and Commands

Control interactions are channel-neutral. Prefer the base `ChannelEndpointQueueBase` hooks first:

- `apply_control_catalog`
- `apply_interaction_status`
- `open_or_update_interaction`
- `resolve_interaction`
- `emit_interaction_result`

Only override channel-specific rendering, such as inline keyboards, slash-command menus, callback payloads, receipts, typing indicators, or transport-specific message editing. Avoid hard-coding Telegram-only assumptions into shared control or core code.

The shared contract is typed data, not UI widgets. Core/control may produce `InteractionMessageSpec`, `InteractionButtonSpec`, `InteractionResult`, status kinds, attachments, and text; the provider decides how those become inline keyboards, menus, edits, reactions, receipts, native commands, or no-op fallbacks. Do not introduce channel-specific callback payloads, button shapes, or slash-command parsing into `core`, `control`, `bunshin`, `llm`, or `memory`.

## Lifecycle and Hot Reload

Channel providers use the ordinary plugin lifecycle. New packages declare a normal
`plugin.toml`, `lifecycle_protocol = "raii.v1"`, and `[channel] endpoint_types`.
Their `start(scope)` returns a ModuleHandle with a ChannelExtension(provider=...).
The provider id equals the plugin id; endpoint bindings and hubs remain owned by
the resident channel runtime.

`rescan_plugins` discovers metadata without reloading existing code. Then use
`manage_plugin operation=attach` for a newly discovered enabled package. Native channel manifests
establish hubs without importing provider code. Legacy
`channel/providers/*/provider.toml` packages are adapted in place; their endpoint
contract is discovered on first plugin activation. Plugin detach or disable keeps
hubs and durable endpoint bindings. Physical removal cleans up the generation
before transferring queued delivery to the recovery socket and removing hubs.
Malformed manifests are errors, not removals. Enable/disable uses plugin settings.

Use `manage_plugin operation=reload` for an existing provider's source, manifest, or provider-wide resource changes. It withdraws endpoint capabilities, stops transports, unloads the old provider, loads the replacement, and restores previously attached endpoints. On failure the provider stays unloaded and capabilities stay withdrawn; endpoint hubs retain queued delivery. Fix the reported problem and retry. This path does not promise an atomic switch or automatic rollback to the old provider.

Provider build code may call `context.register_cleanup(callback)` and expose optional `attach(context)` / `detach(context)` hooks. Own resources through that lifecycle so load failure and unload can release them.

Use `manage_channel_endpoint(operation=restart)` to rebuild one connection through its already loaded provider. It does not reload provider modules or discover new providers. Do not add a redundant endpoint restart after a successful provider reload.

For installation, `pal provider install WHEEL --runtime-root ROOT` and `pal package install PATH --runtime-root ROOT` are offline commands guarded by the runtime lock. In a running Pal use `install_package`, await its result or scheduled completion notice (use `inspect_package_status` if unavailable), and inspect the owner's activation result before adding any rescan/reload. A successful package installation can already perform the provider load.

Never stop, restart, or kill your own hosting service or process from inside the active turn. If a change to Pal core or the recovery socket genuinely requires a full process restart, make the work durable and hand that restart off to the user or an external supervisor.

Useful operations:

- `rescan_plugins`: discover plugin metadata and physical removals; leave unchanged code loaded.
- `manage_plugin operation=attach` / `manage_plugin operation=enable` / `manage_plugin operation=disable`: manage provider plugin generations.
- `list_channel_endpoints`: list configured channel endpoints and provider ids.
- `inspect_channel_state`: inspect the resident hub's inventory and publication state.
- `inspect_channel_endpoint`: inspect one endpoint's lifecycle, authorization, connection health and queue sizes together.
- `manage_channel_endpoint(operation=attach)`: attach one endpoint through its provider.
- `manage_channel_endpoint(operation=detach)`: detach one endpoint through its provider.
- `manage_plugin operation=reload`: explicitly unload and reload one known runtime-root provider by provider id.
- `manage_channel_endpoint(operation=restart)`: restart one endpoint runtime instance without reloading provider code.

## Verification Workflow

Before calling a channel provider done:

1. Inspect current channel provider manager and endpoint contracts.
2. Write the plugin manifest, channel endpoint declaration and plugin entrypoint under `<runtime_root>/plugins/community/<plugin_id>/`. Existing legacy provider packages can keep their layout.
3. Compile provider source with `python -m py_compile`.
4. Test provider loading in isolation or with a temporary runtime root first.
5. Add or preview the `channel_endpoints` row for the provider's endpoint type.
6. Check the package activation receipt and `list_plugins`. Use `manage_plugin operation=attach` for an enabled registered provider and `operation=reload` for in-place changes. After fixing a damaged startup manifest, reload the exact listed `@channel/providers/<id>` location once, then use the provider ID. A scan alone cannot create an endpoint or grant tools. Skip a duplicate load if installation already activated the package. During an active turn, do not restart the Pal service. Leave host upgrades to the external operator.
7. Verify `list_channel_endpoints` shows `provider_id`.
8. Use `inspect_channel_endpoint` for the selected endpoint's lifecycle, authentication, connection health and backlog in one response; inspect partial/unavailable diagnostics rather than treating missing fields as healthy.
9. Dogfood through the real channel if safe; for socket, send `/control` before sending LLM-consuming messages.
10. Detach and attach the endpoint once to prove provider-owned lifecycle is reversible.

## Safety Notes

- Do not expose tokens or secrets in introspection payloads.
- Do not start multiple long-polling instances for the same external account or Telegram bot token.
- Production endpoint rows, credentials, and live polling changes need explicit authorization covering the action. Reuse existing authorization within its scope; do not ask for the same approval again.
- Keep provider failures structured and visible through `runtime_provider_load_errors` or endpoint health.
- Prefer small deterministic transport adapters. Put large protocol clients or sidecars behind provider-owned lifecycle code.
- A provider that touches hardware, local IPC, OS devices, sensors, cameras, microphones, serial ports, GPIO, Bluetooth, or other privileged resources must make that ownership explicit in introspection and cleanly release the resource on detach/reload.
- Ingress should attach a provider-owned `control_scope_key` when it needs custom conversation grouping. Shared routing must consume that key without understanding the channel's internal identifiers.
"""


def builtin_declared_skills(*, module_id: str = "skill") -> tuple[SkillDescriptor, ...]:
    return (
        SkillDescriptor(
            skill_id=PAL_SELF_MAINTENANCE_SKILL_ID,
            module_id=module_id,
            title="Pal Self Maintenance",
            summary="Configure Pal and maintain resident code, shared contracts and coordinated deployments using the CLI and activation guide.",
            manual_text=PAL_SELF_MAINTENANCE_MANUAL,
            activation_terms=(
                "pal self maintenance", "self maintenance", "repair pal", "pal source repair",
                "prompt boundary", "system prompt refactoring", "自我维护", "维护 Pal",
                "修复 Pal", "维护流程", "提示词边界", "内置维护 skill",
                "自我修改", "如何配置 Pal", "怎么配置 Pal", "Pal怎么配置", "pal cli", "configure pal", "pal configuration",
                "search provider configuration", "搜索后端配置", "搜索凭证", "切换搜索引擎",
                "cache reminder", "缓存提醒", "bunshin profile configuration", "bunshin family configuration",
            ),
            capability_refs=("search_tools", "search_skills", "inject_skill", "run_shell"),
            applicability_star=SkillApplicabilitySTAR(
                situation="The user asks how to configure Pal or requests modification of Pal itself.",
                task="Explain the exact configuration steps or implement an authorized change with an accurate activation outcome.",
                action="Inspect evidence and diffs, choose the owning surface, implement, verify, and load or hand off.",
                result="The requested maintenance is verified without redundant approval or unsafe self-restart.",
            ),
            use_when="Use for Pal configuration questions, CLI guidance, self-modification, source/config repairs, and prompt-boundary refactoring.",
            avoid_when="Avoid for ordinary user projects or runtime status questions that need only live introspection.",
            source_format="internal_skill",
            source_refs=(
                "pal.skill.builtin_skills", "pal.core.prompt", "pal.main",
                "pal.core.runtime_config", "docs/pal_skill_contract.md",
            ),
            metadata={"internal": True},
        ),
        SkillDescriptor(
            skill_id=PAL_PLUGIN_DEVELOPMENT_SKILL_ID,
            module_id=module_id,
            title="Pal Plugin Development and Maintenance",
            summary="Develop and repair Pal plugins, update installed packages, reload plugin code and verify live capabilities.",
            manual_text=PAL_PLUGIN_DEVELOPMENT_MANUAL,
            activation_terms=(
                "pal plugin",
                "plugin development",
                "plugin maintenance", "update plugin", "reload plugin", "install palpkg",
                "插件维护", "更新插件", "重载插件", "开发插件",
                "develop plugin",
                "create plugin",
                "extend capability",
                "capability extension",
                "build_plugin",
                "ModuleHandle",
                "capability_node",
                "capability_action",
                "hot refresh",
            ),
            capability_refs=('install_package', 'inspect_package_status', 'rescan_plugins', 'manage_plugin', 'search_tools', 'call_tool'),
            applicability_star=SkillApplicabilitySTAR(
                situation="A capability belongs to an installed plugin or needs a new plugin.",
                task="Develop, update or repair the plugin and verify its intended activation state.",
                action="Use the package or plugin lifecycle for updates and the public plugin contracts for development.",
                result="The intended generation and its affected capabilities are verified.",
            ),
            use_when=(
                "Use to install, update, reload or debug a plugin, add a plugin, extend its capabilities, "
                "or explain how a Pal plugin should be structured."
            ),
            avoid_when="Avoid when the change clearly belongs in core runtime contracts or security policy.",
            source_format="internal_skill",
            source_refs=("pal.skill.builtin_skills",),
            metadata={"internal": True},
        ),
        SkillDescriptor(
            skill_id=PAL_LLM_MODEL_HOOK_ENDPOINT_DEVELOPMENT_SKILL_ID,
            module_id=module_id,
            title="Pal LLM Model Hook and Endpoint Development",
            summary="Develop and validate exact-model hooks and matching endpoint rows safely.",
            manual_text=PAL_LLM_MODEL_HOOK_ENDPOINT_DEVELOPMENT_MANUAL,
            activation_terms=(
                "llm endpoint",
                "model hook",
                "endpoint hook",
                "runtime model hook",
                "new model provider",
                "add llm provider",
                "llm/models",
                "refresh_llm_endpoint",
            ),
            capability_refs=(
                "inspect_llm",
            ),
            applicability_star=SkillApplicabilitySTAR(
                situation="Pal needs to tune one exact model or add validated endpoint metadata.",
                task="Create or update a runtime-root exact-model hook and matching endpoint metadata without destabilizing PalCore.",
                action="Use the model-hook contract, endpoint checklist, isolated tests, and user-controlled refresh handoff.",
                result="The model hook and endpoint are ready to load, with tests completed and production refresh left to the user.",
            ),
            use_when=(
                "Use when the user asks Pal to add an LLM endpoint, add an exact-model request hook, "
                "or prepare a new model integration using one of Pal's built-in wire shapes."
            ),
            avoid_when=(
                "Avoid for Pal plugins, channel endpoints such as Telegram/socket, or ordinary endpoint switching that "
                "does not require model-hook code."
            ),
            source_format="internal_skill",
            source_refs=("pal.skill.builtin_skills", "docs/pal_llm_contract.md"),
            metadata={"internal": True, "requires_user_refresh": True},
        ),
        SkillDescriptor(
            skill_id=PAL_CHANNEL_PROVIDER_DEVELOPMENT_SKILL_ID,
            module_id=module_id,
            title="Pal Channel Provider Development",
            summary="Develop and validate runtime-root channel providers, endpoint rows, and channel-specific interactions.",
            manual_text=PAL_CHANNEL_PROVIDER_DEVELOPMENT_MANUAL,
            activation_terms=(
                "channel provider",
                "channel endpoint",
                "channel integration",
                "new channel",
                "add channel",
                "runtime channel provider",
                "channel/providers",
                "provider.toml",
                "ChannelEndpointProviderManager",
                "FactoryChannelProvider",
                "ChannelEndpointQueueBase",
                "telegram channel",
                "socket channel",
            ),
            capability_refs=(
                "rescan_plugins",
                "list_channel_endpoints",
                "inspect_channel_endpoint",
                "manage_channel_endpoint",
                "manage_plugin",
            ),
            applicability_star=SkillApplicabilitySTAR(
                situation="Pal needs to add or repair a channel integration without pushing transport details into core.",
                task="Create a runtime-root channel provider, endpoint implementation, and matching endpoint metadata.",
                action="Use the provider.toml layout, build_channel_provider contract, lifecycle boundary, and dogfood checklist.",
                result="The channel provider rescans, hydrates endpoints, exposes provider-owned introspection, and can be attached or detached safely.",
            ),
            use_when=(
                "Use when the user asks Pal to create, review, repair, or hot-load a channel provider, channel endpoint, "
                "slash-command handling path, inline interaction rendering, or runtime-root channel integration."
            ),
            avoid_when=(
                "Avoid for ordinary Pal plugins, LLM model hooks, or changes that only switch an existing endpoint "
                "without adding provider or endpoint code."
            ),
            sanitization_notes=(
                "Provider secrets must remain write-only.",
                "Live polling or external account attachment needs explicit user approval.",
            ),
            source_format="internal_skill",
            source_refs=("pal.skill.builtin_skills", "python/pal/channel/README.md"),
            metadata={"internal": True, "runtime_root_layout": "channel/providers/<provider_id>/provider.toml"},
        ),
    )
