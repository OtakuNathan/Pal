# python_boundary_reference — production-Python differential oracle

Python comparison files live under [tests/native_support/reference](../../tests/native_support/reference/).

The separately runnable reference side of the native-core differential. Its public
contract is `../contracts/pal_native_reference.pyi`; the launcher side is
`reference_launch(EdgeConfig const&)` in `../include/pal_native/python_edge.hpp`.

## Selecting an independent checkout

Set `PAL_NATIVE_SINK_REFERENCE_ROOT` to the top level of an unmodified
legacy checkout to run the reference child from that source. Accepted pins
are the original experiment revision `8ad7788c` and production legacy
`27874658`. After verifying the corpus, the child checks the Git root,
revision, clean source tree and imported package location. It records the
full revision on stderr. The restore step uses that revision's own
`runtime_app` helper. An unavailable or mismatched source fails the run.
Only the child launcher selects the source. Importing ReferenceSession
directly in a checkout test uses the local fixture even when its parent
environment carries a path intended for child processes. The child checks
the loaded assembly against the verified revision before reporting it.
Without the variable the child uses the checkout fixture, which does not
demonstrate independent legacy parity.

The embedded effect adapter keeps its own import path. The two interpreters
can therefore have different prompt instructions and tool names. Neither
the raw evidence comparison nor the observable projection drops these
differences. Use installed CLI runs for release acceptance.

## What runs

`pal_native_reference.main(argv)` takes exactly seven literal arguments built from
`EdgeConfig`: `script`, `wire`, package path, lowercase package SHA-256, private
recovery root, evidence directory, positive capacity. The package is verified
before anything else, then the child:

* opens its own verified `FixtureView` through `pal_native_corpus`;
* opens one `reference`-origin writer through `pal_native_evidence`;
* assembles the real Python resident — `PalCore`, turn executor, execution
  runtime, `MemoryService`, prompt/LLM codec pipeline, resident history owner,
  checkpoint store and restore — under the private recovery root;
* drives the verified ingress and schedule programs at their actual gate
  occurrences, and records what the resident did.

Every frozen selection is replayed on both wires. Only three ends are scripted,
and each consumes exactly the verified record that matches the actual boundary
identity:

| end | production path | scripted part |
| --- | --- | --- |
| model | `ShapeEndpointInvoker` + wire codecs (`openai_completion`, `anthropic_messages`) | `LLMJSONTransportPort.frames` from `provider_frames`, grouped by actual send ordinal |
| tool | execution-runtime capability compilation and dispatch | fixture-declared definitions (name, verbatim description, ordered `input_schema` kept as the published MCP schema); the handler consumes `tool_responses` by the wire's actual `call_id` |
| delivery | channel port `queue_reply`/`queue_status` and local outbox acceptance | remote outcome from `transport_responses`, looked up by the bound accepted receipt id |

## Boundaries, gates and evidence

Gate reaches are counted per incarnation: `model_stream_open` when the frame
group for an actual send was found, `first_tool_in_flight` at each tool issue,
`delivery_pending` at local acceptance, `accepted_round_saved` when the resident's
own round checkpoint is durable. A plain rendezvous row holds the scripted
program at that gate; a `FaultStep` arms one injection at its named site
(`authority_check`, `tool_after_issue`, `outbox_before_accept`, `remote_delivery`,
`close_checkpoint`).

Recorded lanes: reference `resident` marks (`queued_user`, `admission_refused`,
`reserved`, `effect_submitted`/`effect_completed` — including the `present_update`
TraceOp for continuing pre-tool text — `local_reply_accepted`, `point_saved`/
`point_degraded`, `program_finished`, `stale`, `released`, `failure`), canonical
`history` (`admission`, `close`, `restore`), `provider` actual encoded
body/prefix/tools/replay/route, `tool` issue/result/fault, `outbox`
accepted/rejected, `delivery`, and `closure` only for a real close with the v1
ExitKind/MemoryStatus/ClosePoint/Fault/Extent/fence vocabulary. Fields the
resident does not expose are `null`; nothing is inferred from the schedule.

Continuing pre-tool text (`_pal_turn_continues`) is a presentation update: it
records `effect_submitted`/`effect_completed` with `present_update` and creates no
outbox/delivery record, `local_reply_accepted` mark or `reply:N` slot. The same
applies to the production cross-scope interjection acknowledgement, which replies
on the queued message's own binding rather than this turn's opening delivery
authority.

Resident decisions use the declared alternatives: `program_finished` carries the
observed ExitKind, `released` the released turn kind, `failure` its
`[FaultKind, Extent]`, and a stale receipt uses the PRESENTED lease as its prefix
with the live successor only in the reduction's expected identity.

Stop stimuli post the production normal interrupt (`reason="interrupted"`; the
repeated rows at one held gate post repeatedly). Before acceptance the draft is
discarded and no tool runs; after acceptance the whole ordered batch drains with
real results, settles its round/checkpoint and closes interrupted without another
generation or reply. A lost tool confirmation is inspected before a body record
is claimed: the observed fault and its uncertainty are recorded, no result is
fabricated and the turn stops. Any correlation or missing-body defect fails the
child even when first seen in a worker.

## Lease-race programs

`priority_and_barriers`: enables `quiescing:reset` and `quiescing:shutdown`,
posts the first ingress and confirms it is queued with no lease, probes
background admission through the production reducer (barrier), clears only the
reset barrier and probes again, clears shutdown and lets the queued chat take its
reservation. At the held `first_tool_in_flight` call it posts the second ingress,
waits for that chat's queue to observe it, and releases the gate; the interjection
is acknowledged at the post-batch safe point, not admitted as a second lease, and
the opening reply binding is unchanged.

`stale_teardown`: posts the first ingress and lets it finish, retaining the
released lease (turn id, kind, generation). It posts the successor and, at the
held `model_stream_open`, presents exactly one duplicate `task_finished` for the
retained lease to the real scheduler, records the `stale` reduction (presented
lease, live successor, phase before mutation), checks successor ownership, and
releases the gate.

## Restart

At `accepted_round_saved` the first incarnation seals the matching evidence cut
and atomically publishes `restart-ready.v1` (lowercase corpus SHA-256 plus LF)
only after the durable round point and after arming its termination signal
handlers, then waits for supervised termination before
the next generate or turn closure. Incarnation 2 restores the same point through
the existing restore (which normalizes the in-flight turn to interrupted),
verifies the interrupted history keeps its original ordered tool pairs, records
the `restore` history boundary and finishes without new ingress, model send, tool
issue or reply. A slice with post-cut send or reply rows is rejected.
