"""Native owner receipts and the real HistoryRoot payload/metadata seam."""
from __future__ import annotations

from dataclasses import replace
import threading
from types import SimpleNamespace

import pytest

from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
from pal.memory.history_contracts import CutPosition
from pal.memory.history_owner import (
    HistoryOwnerError, HistoryOwnerState, NativeHistoryOwner, OwnerChangeKind,
    OwnerStatus, PythonHistoryOwner, native_history_owner_factory,
)
from pal.memory.history_root import HistoryRoot, HistoryRootError
from pal.memory.turn_ir import L1TurnIR, L1TurnState, L1TurnProtocolError
from tests.test_native_live_bridge import native_module  # noqa: F401
from tests.test_history_root_authority import _Candidate


def initial():
    return HistoryOwnerState("inc", CutPosition(0, 0, 0, "cut"), 0)


def test_typed_portal_history_owner_reservation(native_module):
    if not getattr(native_module, "HISTORY_CUT_ENABLED", False):
        pytest.skip("history cut native extension required")
    owner = NativeHistoryOwner(native_module.HistoryCut, initial())
    promoted = HistoryOwnerState("inc", CutPosition(1, 0, 1, "next"), 0)
    ticket = owner.prepare(OwnerChangeKind.PROMOTE, initial(), promoted)
    assert owner.read() == initial()
    with pytest.raises(HistoryOwnerError) as error:
        owner.prepare(OwnerChangeKind.PROMOTE, initial(), promoted)
    assert error.value.status is OwnerStatus.BUSY
    with pytest.raises(HistoryOwnerError) as error:
        owner.publish(ticket + 1)
    assert error.value.status is OwnerStatus.WRONG_TICKET
    owner.abort(ticket)
    assert owner.read() == initial()
    with pytest.raises(HistoryOwnerError):
        owner.publish(ticket)
    ticket2 = owner.prepare(OwnerChangeKind.PROMOTE, initial(), promoted)
    assert ticket2 != ticket
    owner.publish(ticket2)
    assert owner.read() == promoted
    with pytest.raises(HistoryOwnerError) as error:
        owner.prepare(OwnerChangeKind.RESTORE, initial(), promoted)
    assert error.value.status is OwnerStatus.STALE
    # Foreign threads cannot read or mutate this owner.
    outcomes = []

    def read():
        try:
            owner.read()
        except HistoryOwnerError as exc:
            outcomes.append(exc.status)

    thread = threading.Thread(target=read)
    thread.start()
    thread.join(2)
    assert outcomes == [OwnerStatus.WRONG_OWNER]


@pytest.mark.parametrize("value", [-1, 2**64, True, "1"])
def test_portal_counter_conversion_is_exact(native_module, value):
    if not getattr(native_module, "HISTORY_CUT_ENABLED", False):
        pytest.skip("history cut native extension required")
    with pytest.raises((TypeError, ValueError, RuntimeError)):
        native_module.HistoryCut(("inc", "cut", value, 0, 0, 0))
    obj = native_module.HistoryCut(("inc", "cut", 0, 0, 2**64-1, 2**64-1))
    assert obj.read() == (0, ("inc", "cut", 0, 0, 2**64-1, 2**64-1))


def test_feature_absence_is_explicit():
    with pytest.raises(RuntimeError, match="history-enabled"):
        native_history_owner_factory(SimpleNamespace())


@pytest.fixture(params=["python", "native"])
def factory(request):
    if request.param == "python":
        return PythonHistoryOwner
    module = request.getfixturevalue("native_module")
    if not getattr(module, "HISTORY_CUT_ENABLED", False):
        pytest.skip("history cut native extension required")
    return native_history_owner_factory(module)


def test_checkpoint_facts_follow_exact_cut_and_run_owner(factory):
    root = HistoryRoot(owner_factory=factory)
    owner = root._owner
    base = owner.read()
    stamp = owner.checkpoint_stamp()
    assert root.checkpoint_facts() == (stamp, None)
    owner.open_run("direct", base)
    assert root.active_run is None  # no facade run object was constructed
    assert root.checkpoint_facts() == (stamp, ("direct", "running"))
    owner.ready_run("direct", "candidate")
    assert root.checkpoint_facts() == (stamp, ("direct", "ready"))
    owner.close_run("direct", cancelled=True)
    assert root.checkpoint_facts() == (stamp, None)
    promoted = replace(base, cut=CutPosition(1, 0, 1, "next"))
    pending = owner.prepare(OwnerChangeKind.PROMOTE, base, promoted)
    assert root.checkpoint_facts() == (stamp, None)
    owner.publish(pending)
    assert root.checkpoint_facts() == (owner.checkpoint_stamp(), None)
    assert owner.read() == promoted


def message(role, body, identity):
    return LLMMessageIR(role=role, parts=(TextPartIR(body),), message_id=identity)


def root_for_compact(factory):
    root = HistoryRoot(owner_factory=factory)
    root.store.append(L1TurnIR(
        turn_id="left", messages=(message(MessageRole.USER, "question", "l1"),
                                  message(MessageRole.ASSISTANT, "answer", "l2")),
        state=L1TurnState.SETTLED,
    ))
    root.promote()
    root.begin_right_turn("right", user_message=message(MessageRole.USER, "pending", "r1"))
    root.begin_compact("compact", reason="offline")
    root.mark_ready("compact", _Candidate("seed"), candidate_id="candidate")
    return root


def test_metadata_and_physical_history_publish_before_listener(factory):
    root = root_for_compact(factory)
    cut = root.cut
    generation = root.left_generation
    right = root.right_messages()
    observed = []

    def listener(old, new):
        observed.append((root.cut, root.left_generation, root.last_run.phase.value, root.right_messages()))

    root.store.add_change_listener(listener)
    outcome = root.commit("compact")
    assert outcome.status == "committed"
    assert len(observed) == 1
    new_cut, new_generation, phase, new_right = observed[0]
    assert new_cut.revision == cut.revision + 1
    assert new_generation == generation + 1 and phase == "committed"
    assert new_right == right
    assert "_cut" not in root.__dict__ and "_incarnation" not in root.__dict__


def test_failed_store_validation_aborts_reservation_and_retry_works(factory):
    root = root_for_compact(factory)
    owner = root.owner_state()
    turns = root.all_turns()
    notices = []

    def listener(old, new):
        notices.append(new)

    def reject(new):
        raise ValueError("validator refused")

    root.store.add_change_listener(listener, validate=reject)
    with pytest.raises(ValueError, match="validator refused"):
        root.commit("compact")
    assert root.owner_state() == owner and root.all_turns() == turns
    assert not notices
    root.store.remove_change_listener(listener)
    assert root.commit("compact").status == "committed"


def test_reentrant_validator_cannot_overwrite_new_right(factory):
    root = root_for_compact(factory)
    before = root.cut
    armed = True

    def listener(old, new):
        pass

    def mutate(new):
        nonlocal armed
        if armed:
            armed = False
            root.append_right_user("right", message(MessageRole.USER, "late R", "r2"))

    root.store.add_change_listener(listener, validate=mutate)
    with pytest.raises(L1TurnProtocolError, match="changed during replacement preparation"):
        root.commit("compact")
    assert root.cut == before
    assert [m.message_id for m in root.right_messages()] == ["r1", "r2"]
    root.store.remove_change_listener(listener)
    assert root.commit("compact").status == "committed"
    assert [m.message_id for m in root.right_messages()] == ["r1", "r2"]


def test_reset_publishes_new_incarnation_before_listener(factory):
    root = root_for_compact(factory)
    before = root.incarnation
    token = root.producer_token("right")
    seen = []
    root.store.add_change_listener(lambda old, new: seen.append(
        (root.incarnation, root.cut.turn_count, root.all_turns(), root.active_run)
    ))
    root.reset()
    assert seen == [(root.incarnation, 0, (), None)]
    assert root.incarnation != before
    with pytest.raises(HistoryRootError):
        root._require_incarnation(token)


def test_reentrant_budget_guard_cannot_publish_stale_cut(factory):
    root = HistoryRoot(owner_factory=factory)
    root.store.append(L1TurnIR(turn_id="left", messages=(message(MessageRole.USER, "q", "l1"),
        message(MessageRole.ASSISTANT, "a", "l2")), state=L1TurnState.SETTLED))

    def guard(candidate):
        root.promote()
        return True

    with pytest.raises(HistoryOwnerError) as error:
        root.promote(budget_guard=guard)
    assert error.value.status is OwnerStatus.STALE
    assert root.cut.turn_count == 1 and root.cut.revision == 1


def test_forged_submission_target_cannot_move_cut_beyond_captured_prefix(factory):
    root = HistoryRoot(owner_factory=factory)
    root.begin_right_turn("right", user_message=message(MessageRole.USER, "q", "r1"))
    ids = ["r1"]
    prepared = root.prepare_submission(ids)
    assert prepared.messages
    owner = root.owner_state()
    forged = replace(prepared, target=CutPosition(100, 0))
    assert not root.commit_submission(forged, ids)
    assert root.owner_state() == owner
    assert root.commit_submission(prepared, ids)
    assert root.cut.turn_count == 0 and root.cut.intra_messages == 1


def test_reentrant_budget_guard_cannot_replace_source(factory):
    root = HistoryRoot(owner_factory=factory)
    source = L1TurnIR(turn_id="left", messages=(message(MessageRole.USER, "q", "l1"),
        message(MessageRole.ASSISTANT, "a", "l2")), state=L1TurnState.SETTLED)
    root.store.append(source)

    def guard(candidate):
        root.store.replace(replace(source, revision=source.revision+1,
            messages=(source.messages[0], message(MessageRole.ASSISTANT, "changed", "l2"))))
        return True

    before = root.cut
    with pytest.raises(HistoryRootError, match="source changed"):
        root.promote(budget_guard=guard)
    assert root.cut == before


def test_borrowed_context_has_independent_selected_owner(factory):
    from pal.memory.service import MemoryService

    service = MemoryService(history_owner_factory=factory)
    root = service.history_root
    root.store.append(L1TurnIR(turn_id="left", messages=(message(MessageRole.USER, "q", "l1"),
        message(MessageRole.ASSISTANT, "a", "l2")), state=L1TurnState.SETTLED))
    root.promote()
    prior = root.owner_state()
    borrowed = service.borrow_context()
    assert type(borrowed.history_root._owner) is type(root._owner)
    assert borrowed.history_root._owner is not root._owner
    assert borrowed.history_root.left_messages() == root.left_messages()
    borrowed.history_root.reset()
    assert root.owner_state() == prior and root.left_messages()


def test_reset_validation_failure_does_not_cancel_live_compact(factory):
    root = root_for_compact(factory)
    before = root.owner_state()
    turns = root.all_turns()

    def listener(old, new):
        pytest.fail("failed reset must not notify")

    def reject(new):
        raise ValueError("reset validator refused")

    root.store.add_change_listener(listener, validate=reject)
    with pytest.raises(ValueError, match="reset validator refused"):
        root.reset()
    assert root.owner_state() == before and root.all_turns() == turns
    assert root.active_run is not None and root.active_run.phase.value == "ready"
    root.store.remove_change_listener(listener)
    root.reset()
    assert root.active_run is None and root.all_turns() == ()


def test_owner_cannot_publish_install_after_cancel_or_without_candidate(factory):
    from pal.memory.history_contracts import CompactPhase

    owner = factory(initial())
    target = HistoryOwnerState("inc", CutPosition(1, 0, 1, "install"), 1)
    with pytest.raises(HistoryOwnerError) as error:
        owner.prepare(OwnerChangeKind.INSTALL, initial(), target)
    assert error.value.status is OwnerStatus.STALE
    owner.open_run("run", initial())
    with pytest.raises(HistoryOwnerError) as error:
        owner.prepare(OwnerChangeKind.INSTALL, initial(), target, run_id="run")
    assert error.value.status is OwnerStatus.INVALID
    owner.ready_run("run", "accepted")
    with pytest.raises(HistoryOwnerError) as error:
        owner.prepare(OwnerChangeKind.INSTALL, initial(), target,
                      run_id="run", candidate_id="rejected")
    assert error.value.status is OwnerStatus.CANDIDATE_CONFLICT
    ticket = owner.prepare(OwnerChangeKind.INSTALL, initial(), target,
                           run_id="run", candidate_id="accepted")
    owner.close_run("run", cancelled=True)
    for publish in (owner.check_publish, owner.publish):
        with pytest.raises(HistoryOwnerError) as error:
            publish(ticket)
        assert error.value.status is OwnerStatus.TERMINAL_RUN
    assert owner.read() == initial()
    owner.abort(ticket)
    assert owner.read_run("run").phase is CompactPhase.CANCELLED
    assert owner.read_run("run").candidate_id == "accepted"
    with pytest.raises(HistoryOwnerError) as error:
        owner.open_run("run", initial())
    assert error.value.status is OwnerStatus.DUPLICATE_RUN
    owner.open_run("next", initial())
    owner.ready_run("next", "")
    ticket = owner.prepare(OwnerChangeKind.INSTALL, initial(), target, run_id="next")
    assert owner.read_run("next").phase is CompactPhase.READY
    owner.check_publish(ticket)
    assert owner.publish(ticket) is None
    assert owner.read() == target
    run = owner.read_run("next")
    assert run.phase is CompactPhase.COMMITTED and run.committed_left_revision == 1
    with pytest.raises(HistoryOwnerError) as error:
        owner.close_run("next", cancelled=False)
    assert error.value.status is OwnerStatus.TERMINAL_RUN


@pytest.mark.parametrize("cancelled", [True, False])
def test_validator_terminal_event_beats_prepared_install(factory, cancelled):
    from pal.memory.history_contracts import CompactPhase, TerminalClosed

    root = root_for_compact(factory)
    run = root.active_run
    before, turns = root._owner_state(), root.all_turns()
    events = []

    def listener(old, new):
        events.append(new)

    def validator(new):
        root.close_run("compact", cancelled=cancelled, reason="validator won")

    root.store.add_change_listener(listener, validate=validator)
    with pytest.raises(TerminalClosed):
        root.commit("compact")
    assert root._owner_state() == before and root.all_turns() == turns
    assert events == []
    phase = CompactPhase.CANCELLED if cancelled else CompactPhase.FAILED
    assert run.phase is phase and run.candidate is None and run.snapshot.turns == ()
    assert root._owner.read_run("compact") == run.state
    assert root.close_run("compact", cancelled=not cancelled).status == phase.value
    root.store.remove_change_listener(listener)
    root.begin_compact("new", reason="retry")
    root.mark_ready("new", _Candidate("fresh"), candidate_id="next")
    assert root.commit("new").status == "committed"


def test_reset_receipt_preserves_old_view_and_releases_native_archive(factory):
    from pal.memory.history_contracts import CompactPhase

    root = root_for_compact(factory)
    run = root.active_run
    root.reset()
    assert run.phase is CompactPhase.CANCELLED and run.winner == "cancelled"
    assert run.candidate_id == "candidate" and run.terminal_detail == "reset"
    assert run.candidate is None and run.snapshot.turns == ()
    assert root.run_record("compact") is None and root.close_run("compact", cancelled=True) is None
    with pytest.raises(HistoryOwnerError) as error:
        root._owner.read_run("compact")
    assert error.value.status is OwnerStatus.STALE
    # A new incarnation may deliberately reuse a token; the old payload
    # continues to expose its sealed receipt, not the new run's phase.
    root.store.append(L1TurnIR(
        turn_id="fresh", messages=(message(MessageRole.USER, "q", "fresh-q"),
                                   message(MessageRole.ASSISTANT, "a", "fresh-a")),
        state=L1TurnState.SETTLED,
    ))
    root.promote()
    root.begin_compact("compact", reason="new incarnation")
    assert root.active_run.phase is CompactPhase.RUNNING
    assert run.phase is CompactPhase.CANCELLED


def test_cut_only_wheel_cannot_silently_select_legacy_run_authority():
    with pytest.raises(RuntimeError, match="history-enabled"):
        native_history_owner_factory(SimpleNamespace(HISTORY_CUT_ENABLED=1))

def test_old_cut_wheel_cannot_bind_checkpoint_owner():
    with pytest.raises(RuntimeError, match="history-enabled"):
        native_history_owner_factory(SimpleNamespace(HISTORY_CUT_ENABLED=1, HISTORY_RUN_ENABLED=1,
                                                     HISTORY_CUT_CHECKPOINT_ENABLED=0))
