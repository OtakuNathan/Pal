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
| `pal_native_edge_ports.py` | the narrow production composition: `MemoryService` L1, prompt projection and shape codec, encrypted journal/checkpoint stores with the memory snapshot pair, published-capability check at use, `ChannelRuntime.queue_reply` |

Nothing here parses or re-implements the corpus or evidence formats: `pal_native_corpus`
and `pal_native_evidence` own them and are imported.

## Pinned Portal binding (composition gap)

`python_edge.hpp` requires "the supplied pinned Portal binding, not a surrogate ABI. If
unavailable, report the missing dependency before opening the session."

Portal (`OtakuNathan/portal` @ `7ae55b01a82ee6acb0fe97ef1990abd32b1d30e0`) and its public
C++ surface are not part of this sandbox, so this module does **not** guess that API and
does **not** fall back to CPython's C API. `open_portal_owner` therefore reports the
missing pin unless the isolated build defines `PAL_NATIVE_PINNED_PORTAL` and compiles the
pinned adapter (local source override) that provides:

```
std::unique_ptr<Owner> open_pinned_portal_owner(OwnerConfig config);
```

That adapter is mechanical against the schema below: it must drive `pal_native_edge.py`
on its own interpreter/asyncio thread, one coarse call per native effect, map the JSON
terminal back into `Terminal<Op>`, and route `GatePort::arrive` through the embedding.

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

- **Memory L1 / persistence**: `MemoryService` for turns, assistant publication and tool
  results; the encrypted `ResidentJournalStore`/`ResidentCheckpointStore` pair with
  `MemoryRuntimeStatePort` for the snapshot document; restore installs the prepared
  state before any work is accepted.
- **Prompt IR / codec**: the canonical request is built from the published L1 store with
  `MemoryService.project_continuity`, encoded by the production shape codec selected for
  the run's wire, and the offline frame group is decoded by that same codec as the
  `_JSONFrame` transport type. Provider evidence records the actual body, ordered prefix,
  ordered tool schemas, native replay and cache route before I/O.
- **Publication / capability**: `accept` publishes the canonical assistant once through
  `upsert_l1_assistant` and publishes the accepted calls; invocation re-checks that
  published capability at use, so a revocation never runs the body.
- **Outbox / delivery**: `ChannelRuntime.queue_reply` gives the local acceptance receipt;
  the fixture transport row is a separate delivery observation and never rewrites it.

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
