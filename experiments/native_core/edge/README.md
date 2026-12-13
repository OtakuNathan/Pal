# python_boundary_edge — native effect port over one in-process Python session

Implements the frozen contract `experiments/native_core/include/pal_native/python_edge.hpp`
(`PythonEdge`, `EdgeConfig`, `Gate`, `EdgeClose`) and the typed `EffectPort` of
`pal_native/effects.hpp`.

## Files

| file | owns |
| --- | --- |
| `edge_session.cpp`, `edge_session.hpp` | `PythonEdge::open`, the session state machine (opening → ready → draining → closed), bounded ticket-correlated admission with reserved completion capacity, generation cancellation, session-scoped handles, fixture gate rendezvous, bounded native capture, idempotent close report |
| `edge_owner.hpp` | the narrow interpreter-owner seam: one typed call per effect plus lifecycle, and the `GatePort` rendezvous |
| `portal_owner.cpp` | the production binding factory: pinned Portal in-process session, or a diagnostic naming the missing pin (never a surrogate ABI) |
| `sha256.cpp`, `sha256.hpp` | streaming SHA-256 used to verify the immutable corpus package before any service attaches |
| `pal_native_edge.py` | the Python side of the same session: pinned operation schema, fixture cursors and correlation, schedule/gate/fault arming, capability check at use, local outbox versus remote delivery, two-stage close, evidence feed |
| `pal_native_edge_ports.py` | the session's L1, draft/text handles and `ChannelRuntime.queue_reply`; adapts operations to the shared production effects |
| `pal_native_round_host.py` | the owner-local `AgentTurnRuntime`, real LLM endpoint/transport, Execution registry and `ResidentHistory`; drives individual effects without a Python resident scheduler |
| `pal_native_fixture_contract.py`, `pal_native_provider_observation.py` | common fixture endpoint/capability definitions and actual provider evidence, consumed by both native and reference paths |

Nothing here parses or re-implements the corpus or evidence formats: `pal_native_corpus`
and `pal_native_evidence` own them and are imported.

## Pinned Portal binding

`python_edge.hpp` requires "the supplied pinned Portal binding, not a surrogate ABI. If
unavailable, report the missing dependency before opening the session."

The isolated executable defines `PAL_NATIVE_PINNED_PORTAL` and compiles
`pinned_portal_owner.cpp` against the local Portal checkout. Use
`OtakuNathan/portal` at `7ae55b01a82ee6acb0fe97ef1990abd32b1d30e0` with the
Python binding extension: strict `bool` conversion and a raw `PyObject*` result
that transfers one new reference to `Session::object_t`. The handle is never
passed as an `object_ref` value. The unextended pin alone cannot build this binding.

CPython initializes on the existing edge owner thread and is finalized there
only after releasing the session. Bootstrap uses the CPython embedding API;
all session calls and gate callbacks use Portal declarations. Each effect sends
one ordered payload, receives one typed terminal, and preserves distinct close
stages and outbox semantics. Generation abandonment has its own private, typed
lifecycle call to the existing `Session.cancel_generation` method.

`EdgeConfig` validation, digest verification, capacity, gate accounting, cancellation and
the close report are all native and complete; the developer test exercises them over a
fake owner so no interpreter is needed.

## Fixed Python session schema

`pal_native_edge.py` exposes exactly these entry points (`ENTRY_POINTS`):

```python
open_session(config_json: str, gates) -> Session
Session.call_json(operation: str, payload_json: str) -> str
Session.observe_resident(fields_json: str) -> None
Session.checkpoint_json(reason: str) -> str          # saved | degraded | not_attempted | unconfirmed
Session.seal_restart_cut() -> None
Session.finish() -> None
Session.abort(diagnostic: str) -> None
Session.shutdown() -> None
```

`config_json` fields: `script`, `wire`, `corpus_file`, `corpus_sha256`, `recovery_root`,
`evidence_dir`, `capacity`, `resume`.

`operation`/payload array order is pinned in `SCHEMA` and validated once at startup:

| operation | payload array | terminal |
| --- | --- | --- |
| `open` | `[turn, generation, sequence, message_id, text, binding]` | `{"status":"ok","point":...}` |
| `open_background` | `[turn, generation, sequence, reference]` | `{"status":"ok","point":...}` |
| `preflight` | `[turn, generation, sequence]` | `{"status":"ok","advice":...}` |
| `interject` | `[turn, generation, sequence, prefix]` | `{"status":"ok","acknowledged_prefix":n}` |
| `generate` | `[turn, generation, sequence, round]` | `{"status":"ok","draft":handle}` |
| `accept` | `[turn, generation, sequence, round, draft]` | `{"status":"ok","kind":"batch","batch":h,"calls":[...],"mid_text":h|null}` or `{"status":"ok","kind":"answer","text":h}` |
| `invoke` | `[turn, generation, sequence, round, batch, call_id]` | `{"status":"ok","call_id":...,"tool_ok":bool}` |
| `seal_round` | `[turn, generation, sequence, round]` | `{"status":"ok","point":"saved"|"degraded"}` |
| `present_update` | `[turn, generation, sequence, round, text]` | `{"status":"ok","presented":true}` |
| `reply` | `[turn, generation, sequence, round, text, kind]` (terminal only) | `{"status":"ok","reply_id":...}` |
| `close_turn` | `[turn, generation, sequence, exit_kind, reason]` | `{"status":"close","memory":...,"checkpoint":...,"diagnostic":...}` |

Faults are `{"status":"fault","kind":...,"extent":...}` with the declaration spellings of
`FaultKind`/`Extent`; a production port that needs the resolved host reports
`unsupported/not_applied` with its diagnostic instead of inventing a result.

## Production composition

`pal_native_edge_ports.py` composes the narrow production owners directly:

- **Memory L1 / persistence**: `MemoryService` for turn state, and the production
  `ResidentHistory` writer and `RuntimeSnapshotCoordinator` for encrypted checkpoint,
  submission journal, restore and round/close points.
- **Background observation**: a bounded owner-local registry holds the original
  typed internal event, immutable initiating delivery binding and correlation ID.
  `OpenBackground` consumes the matching single-use reference only after native
  admission; a mismatched or consumed reference does not open L1. A refused source
  or an ended source releases any unconsumed reference, including startup rollback.
  The production package event source is not
  mounted in the isolated fixture yet.
- **Prompt IR / codec**: the existing `AgentTurnRuntime` and `TurnExecutor` compile
  prompts and preflight with the actual `LLMRuntime` and projection owner. The only
  substitute is the verified offline model transport. Both paths use the same fixture
  endpoint, tool publication and actual transport-observation vocabulary.
- **Publication / capability**: `Generate` drains a configured provider and retains
  one private prepared round. `Accept` publishes its canonical L1 contribution and
  projection exactly once, using the shared executor. `Invoke` re-checks the next
  accepted call against live Execution publication, calls the mounted fixture body
  through production Execution and commits the resulting canonical tool receipt.
  `SealRound`, not Python invocation, decides the boundary for the completed batch.
- **Cross-scope interjection**: after L1 accepts a user message, the edge
  queues its acknowledgement on the source binding with the physical
  message ID. A different message ID alone does not create a new control
  scope. Secondary presentation failures are recorded in diagnostics and
  do not roll back the committed input. This presentation is separate from
  the opening turn's terminal reply and consumes no transport fixture row.
- **Outbox / delivery**: `ChannelRuntime.queue_reply` gives the local acceptance receipt;
  the fixture transport row is a separate delivery observation and never rewrites it.

The C++ resident still schedules every effect. The Python owner keeps only
`ExternalTurnContext`, not a `TurnProgram` or `PalCore`. Failure orchestration,
complete interjection and close parity, and non-chat resident features remain
separate migration work. No sidecar implementation is embedded or changed.

Session references (draft, batch, continuing text, terminal answer) come from one
owner-side id space, so a handle can never alias another kind or generation. A confirmed
batch registers its continuing text as a mid-text reference that `present_update`
consumes once on the opening binding (no reply ID, outbox slot or transport response);
the terminal answer reference is consumed by `Reply`, which is terminal only — a
continuing-text reference is refused there and can never take an outbox, delivery or
fixture reply slot. A round seal retires draft, batch
and continuing-text references, while the terminal answer reference survives until the
reply that consumes it or the turn closes.

Fault extents follow `effects.hpp` without over-claiming: each operation marks its
boundary when it is really crossed, an exception after that reports `applied`, an
exception whose crossing cannot be disproved reports `uncertain`, and only a failure
provably before the boundary reports `not_applied`. `unsupported` is reserved for a
production surface that is genuinely unavailable, never for an internal fault.

The isolated edge decides whether a generated handle may be registered
under the same lock that fences its generation. A queued cancellation
prevents issue. A completed private draft proves submission even when
cancellation wins publication. The terminal then carries
`cancelled/applied` without exposing the draft. A successful result
without a draft cannot by itself establish submission and remains
uncertain on abandonment. A typed owner fault retains its own extent.

The Python session drops exactly the matching generation's handles
and asks the port to discard the staged draft by its handle. The
existing Portal exception boundary reports a failed disposal separately
in `EdgeClose.unresolved`. Mandatory turn settlement still runs.
These are rules for the standalone comparison adapter. The installed
resident has a separate native dialogue owner.

## Checks

```
g++ -std=c++20 -Wall -Wextra -pthread \
  -I experiments/native_core/include -I experiments/native_core \
  -I tests/python_boundary_edge/developer \
  -o /tmp/edge_test experiments/native_core/edge/edge_session.cpp \
     experiments/native_core/edge/sha256.cpp experiments/native_core/edge/portal_owner.cpp \
     tests/python_boundary_edge/developer/test_edge_session.cpp
./edge_test

python3 -m unittest discover -s tests/python_boundary_edge/developer -p "test_*.py"
sh tests/python_boundary_edge/verifier/run-tests.sh
```

### Observation ordering

The isolated edge keeps one last successful observation per evidence
lane. A resident trace cites the preceding trace for its turn and
generation. History and provider records cite the last observed resident
trace and the prior observation on their own lane when those identities
match. Missing identities on queue or restore records do not establish
a link. These are observation predecessors, not a reconstruction of
the scheduler's execution order. A trace that arrives after an effect
cannot be retroactively cited by that effect.

The matrix-causes offline replay linked 1534 resident observations, 109
history observations and all 83 provider submissions. The original strict
and observable comparisons still report 13 differences. The separate
receipt and history audit passed. The reference records and both comparison
algorithms are unchanged.
