"""Production-Python oracle child identified by reference_launch in python_edge.hpp.

The launcher supplies the interpreter and literal arguments for this module;
no shell, embedded Portal bridge or native resident. Each process owns exactly
one invocation. Its parent, never this module, supervises and reaps the child.
"""
from collections.abc import Sequence

def main(argv: Sequence[str]) -> int:
    """Run the selected isolated replay; argv excludes the program name.

    Required arguments identify script, wire, immutable package path and digest,
    private recovery root, evidence directory and positive capacity from EdgeConfig.
    Verify the package before effects. Reject invalid or unsafe input with a
    diagnostic and nonzero status. Use only this invocation's Python resident,
    verified fixture streams and reference-origin evidence writer. No live fallback.

    Accept every ReplayName on both WireName values. Drive verified ingress and
    schedule rows at actual gate occurrences. For priority_and_barriers and
    stale_teardown execute the shared lease-race programs at ScheduleRecord in
    pal_native_corpus.pyi, including their startup, held-gate and task-release
    steps. Use this resident's actual identities and reductions, not synthetic
    evidence or a driver-specific control order.

    Mount ordered ToolSchemaRecord values as published definitions: name,
    verbatim description and ordered input_schema. The description need not be
    compiled publication metadata. Verify the actual published schema against
    those same fields; publication never bypasses the authority check at use.
    Correlate authorized calls by the selected wire's actual call IDs in order.
    At tool_after_issue, record actual issue, then apply any armed loss before
    consuming a body response. On lost confirmation record the observed tool
    fault and its extent, not a result, proof of body execution, or a retry.
    A missing required body or any other correlation mismatch fails the child
    even if first detected in a worker; it is not a recoverable tool/model error.

    For stop_before_accept and stop_after_accept post the production normal
    interrupt (reason="interrupted"), including repeated stimuli at the held
    gate. Before acceptance discard the draft and issue no tool. After
    acceptance drain both ordered calls and pair their results, settle the
    round/checkpoint, then close interrupted. Neither path requests another
    generation or queues a replacement reply.

    Continuing pre-tool text (_pal_turn_continues) is a presentation update.
    Map its actual handling between batch acceptance and first tool issue to
    present_update resident evidence; there is no local_reply_accepted mark,
    outbox/delivery record (including on failure), reply:N slot or transport
    row. Only an actual accepted terminal reply binds its receipt
    to a slot; observe remote delivery separately using that binding.

    Feed observed subjects, per-Mark fields and causes in python_edge.hpp v1
    order. Generation is a nonnegative integer or absent (null), never an
    effect name. Record closure only for a real close, with its ExitKind,
    memory state, ClosePoint, optional fault, Extent and fence. Checkpoint
    status text and diagnostic objects are not substitutes for these fields.
    Restore is a history boundary; neither restore nor the cut is an exit kind.

    At restart's accepted_round_saved gate, hold incarnation 1 after the
    accepted tool pairs and round checkpoint are durable but before the next
    generate or turn closure. Seal the matching evidence cut, atomically
    publish restart-ready.v1 (lowercase corpus SHA-256 plus LF), and wait at
    the cut for supervised termination. Do not wait for the turn to go idle.
    After that writer exits, incarnation 2 restores the same point, verifies
    interrupted history with the original ordered pairs, and finishes without
    new ingress, model send, tool issue or reply. Never resume the old turn.
    On normal exit join all producers and finish evidence before returning zero.
    On failure abort incomplete evidence, clean up and return nonzero.
    """
    ...
