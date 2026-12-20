# Core system observations

## Native resident

The resident owns a per-instance `CoreEvents` projection. Producers call
`fire_core_event(topic, payload)` on the owner lane. New stateless topics need
no registration or enum change. Reserve `runtime.snapshot` for the bus. Use
detached JSON objects containing public observation fields. Exclude prompts,
tool arguments, output, credentials and raw error bodies. Routing fields are
private to local observers and must never be forwarded to the model.

The resident sends the Portal `Observation` operation to the published
attachment. A physical provider's `channel_host.py` runs the endpoint
adapter on the provider loop. It tracks typing by turn ID and retains the
start route for teardown. Implement `on_runtime_state`, `on_core_event` and
`send_status` as needed. Avoid a second typing subscription.

A community observer receives the same projection through its
[private observer scope](#community-observers-on-the-native-resident).
The historical in-process registration in `pal.shared.native_observations`
applies only to the comparison host. A service cannot access another
service's listeners through local imports.

Safe-mode observations require an actual recovery session. An ordinary
failure report alone never signals safe-mode entry. Emotion renderers
publish `emotion.renderers.v1` to an authorized peer. `show_emotion` reports
the receipt of each active renderer independently of lossy display events.

### Native panel observations

Subscribe to `turn.start`, `turn.tool_call_before`, `turn.tool_call_after`,
`turn.tool_call_failed`, `turn.end` and `model.changed`. Read the first `runtime.snapshot` and replace
local state on every resync. Direct plugin callbacks can also read
`scope.context.core_event_bus.snapshot()`. A panel needs no LLM port.

* The optional top-level `model` object on snapshots and these events contains
  `endpoint_id`, `model_id`, `effort` and `context_window` when known.
  The event's outer `endpoint_id` still identifies the channel. Catalogue
  updates can publish `model.changed` even outside a turn.
* `successful_request_count` counts successful logical requests across
  endpoints since startup. Other usage fields describe the selected endpoint.
  Display `latest_input_tokens + latest_output_tokens` against the window only
  when `latest_usage_reported` and `latest_provider_response_count == 1`.
  This estimates the last exchange, not the size of a pending prompt.
  `cache_hit_rate` is cumulative `cached_input_tokens / input_tokens` on
  this endpoint. An absent rate means unknown. Never substitute zero.
* Main turns start with `round` and `tool_count` at zero. Tool events report
  the one-based generation round and cumulative calls in this turn.
  Multiple calls can share a round. End includes the final counts even for
  a text-only last round. These are boundary observations, not token updates.
* Match tools by `turn_id` and `call_id`. Show `component` for an indirect
  `call_tool`, otherwise `tool_name`. During execution, the corresponding
  item in `turns` contains `tool` and the latest observed counts. Clear that
  tool on its matching after or failed event and discard the whole turn on end.
  Never relay full local routing objects to an external display.

## Legacy host

`MainContext.core_event_bus` owns system observations and their current-state
snapshot. `turn_event_bus` and `pal.core.turn_events.TurnEventBus` remain aliases
for existing integrations; there is only one bus. New code imports topics from
`pal.core.core_events`.

This is a best-effort observation API, not the Core work queue. It does not enqueue
LLM turns, change failure policy, acknowledge deliveries, or write L1/history.
Memory requests sleep through Core's maintenance interface; Core publishes the
actual transition. Channel subscribes and projects it, rather than owning sleep.
The normal dreaming chat notices and `REPLY_FAILED` recovery flow remain separate.

## Topics

| Topic | Meaning and fields |
| --- | --- |
| `turn.start`, `turn.end` | Existing turn boundaries and routing fields; end includes `success`, `failed`, or `interrupted`. |
| `turn.tool_call_before` | Tool execution starts; `subsystem=execution`, `component`, `tool_name`, `call_id`, optional `turn_id`. |
| `turn.tool_call_failed` | Raw tool result is unsuccessful, **before** possible failure-flow escalation. Same identity fields, `ok=false`. |
| `turn.tool_call_after` | Existing result processing completion with `ok`. Do not also play a failure animation from this event when consuming `tool_call_failed`. |
| `failure.started`, `failure.finished` | Failure handling begins/ends, including report-only paths. `failure_id`, `subsystem`, `component`, `failure_kind`, `severity`, `related_ids`; finish includes verification status or `interrupted`. |
| `failure.safe_mode_started`, `failure.safe_mode_finished` | Actual inline safe-mode repair begins/ends, sharing the failure identity. LLM/persistence report-only paths do not emit these. |
| `memory.sleep` | Actual sleeping transition after maintenance admission and successful required notice, or after service recovery; `subsystem=memory`, `component=dreaming`, `sleeping`. |

Safe-mode tools use the same tool topics with `phase=safe_mode` and `scope_id`.
Temporary `/btw` side turns use the ordinary turn topics with `turn_kind=btw`
and their own turn ID; see [Temporary side questions](btw_side_questions.md).
A turn ID is optional: channel delivery recovery can happen after a turn has ended.
Component identifies the observed failure location, not a proven root cause.
Broadcast payloads omit prompts, tool arguments/results, credentials and exception
bodies. Existing route-specific `tool_activity` still owns detailed tool UI.

## Plugin subscription

In `raii.v1 start(scope)`, use:

```python
observations = scope.subscribe_core_events(
    {"memory.sleep", "turn.tool_call_failed", "failure.started", "failure.finished"},
    max_pending=128,
)
```

Consume `(topic, payload)` with `observations.get(timeout=0.1)` in a plugin-owned
worker, handling `queue.Empty` and checking the worker's stop signal. Do not perform
hardware or socket I/O on Core's thread. Register worker cleanup using `scope.defer`.
The subscription starts only when the candidate plugin is published; scope cleanup
closes it and discards pending events on detach, failed attach or replacement.
`get` uses queue timeout semantics; close does not interrupt an indefinite get.

The first item is `runtime.snapshot`, containing `sleeping`, active `turns`, active
`failures`, and active `safe_modes`. Snapshots are copies, not mutable Core state.
The bounded mailbox never waits for the consumer. On overflow it drops pending
observations and supplies a fresh snapshot followed by the latest event;
`observations.dropped` counts discarded items. Apply start/end identities
idempotently. Transient reactions are not replayed to new subscriptions.

The low-level synchronous `subscribe/unsubscribe` API remains for small trusted
in-process projections and legacy consumers. Callbacks must only enqueue work;
exceptions are isolated and diagnostics bounded. Plugins should use the mailbox API.
`PluginManifest.subscribed_events` is not the registration API for this bus.

## Channel projection and activation

Channel subscribes to Core, forwards snapshots to `endpoint.on_runtime_state`,
and observations to optional `endpoint.on_core_event(topic, payload)`.
Both hooks must only enqueue. Providers may replay their snapshot to reconnecting
clients; transient observations should not enter durable delivery/history queues.
A broken display cannot initiate a new failure flow from these hooks.
Socket providers can override `is_ephemeral_frame(frame)` (default `False`) to
exclude observation frames from delivery ACKs and transport replay. Desktop-avatar
uses this for `core_event` and `runtime_state`; it supplies the current snapshot
at reconnect instead. Ordinary chat retains its existing ACK/recovery semantics.

The desktop-avatar adapter uses `runtime_state` snapshots and `core_event` frames.
Its failure display takes priority over ordinary turn/tool activity; plugins choose
their own animation mappings. Core never publishes animation commands.

Core/Channel/Failure and plugin-host changes require an external full Pal restart.
Provider source/resource updates additionally require their normal installation and
provider reload (or a fresh host); browser resources require refresh. Written source
is not evidence of runtime activation.

`turn.input_admitted` reports an interjection after its L1 append and pending-queue
acknowledgement. It includes the source `endpoint_id`/`request_id`, the owning
`turn_id`, `reply_endpoint_id`/`reply_request_id`, and `scope_key`. This lets a
channel associate a voice interjection with an existing reply without changing
reply authority. It is an observation, not a delivery receipt; consumers must
not infer missing mappings or use it to trigger resubmission. Initial requests
already obtain their mapping from `turn.start`.

## Community observers on the native resident

An installed observer needs a `raii.v1` manifest in
`plugins/community/panel/plugin.toml`, matching plugin ID, version and
entrypoint, plus a sibling `sidecar.json` and a small entry script.
A pure observer can use the following files.

```json
{"protocol":"pal.sidecar.v1","provider":"panel","tools":[],"observations":true}
```

```python
# portal_host.py
from pal.plugins.observer_sidecar import run

if __name__ == "__main__":
    run(__file__)
```

Add `"panel": {"entry": "portal_host.py"}` to `providers` in the host's
[sidecar configuration](native_sidecar_migration.md#attachment-cutover).
Discovery and `subscribed_events` only describe potential topics.
A new host grant requires a new resident composition. A changed plugin in
an approved slot can be reloaded while the resident stays up.

`ObserverScope` starts the declared `build_plugin(context=...)` bundle with
synchronous `start(scope)` in this child. The runtime root supplied to the
plugin is its private state directory. Import siblings when registering.
The scope supplies a local event bus, deferred cleanup and optional
detachable ModuleHandle. A renderer additionally declares its dependency
on `emotion`, the `emotion:emotion` port and
`"provides": ["emotion.renderers.v1"]` in the sidecar declaration. Add the
matching host link with `emotion` as consumer and the panel as provider.
This binding adds no tool, channel or model-visible message.

* Use `scope.subscribe_core_events(topics, max_pending=128)` with a worker
  for blocking I/O. After publication the mailbox starts with a
  `runtime.snapshot`. Resynchronize from subsequent snapshots after gaps.
* For short callbacks, use `scope.context.turn_event_bus.subscribe(topic, handler)`
  and register the corresponding unsubscribe with `scope.defer`. Callbacks
  run on the observer's loop. Keep them short.
* With the plugin management service mounted, reload a changed observer
  through `manage_plugin`. Check the lifecycle receipt. A failed replacement
  can leave it detached. Unpublished candidates receive no events.
  Retirement disconnects the feed and closes mailboxes before deferred
  cleanups and module shutdown. A failed cleanup remains visible for retry.
* Verify a real turn, reload, and another turn. Check one callback per
  subscribed event, no retired listeners, and no change to the tool surface.
