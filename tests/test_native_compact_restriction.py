"""Native and portable compact narrowing select the same closed message boundary."""
import pytest

from pal.llm.ir import MessageRole
from pal.memory.history_root import HistoryRoot, NoBeneficialCompaction
from pal.memory.turn_ir import L1TurnIR, L1TurnState
from tests.test_history_root_authority import _seed_turn
from tests.test_model_compaction_strategies import source_memory
from tests.test_native_frozen_span import msg, native_root  # noqa: F401
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.mark.parametrize("floor", ["empty", "seed", "admitted"])
def test_narrow_frozen_span_at_closed_response(native_module, native_root, floor, monkeypatch):
    if not getattr(native_module, "HISTORY_COMPACT_RESTRICTION_ENABLED", False):
        pytest.skip("requires native compact restriction")
    records = source_memory().history_root.all_turns()
    results = []
    for is_native, root in ((False, HistoryRoot()), (True, native_root())):
        if floor == "seed":
            root.store.append(_seed_turn())
            root.promote()
        for i, record in enumerate(records):
            root.store.append(record)
            if i == 0 and floor == "admitted":
                root.promote()
        captured = root.begin_compact("run", reason="tier limit", include_completed_tail=True)
        with monkeypatch.context() as patch:
            if is_native:
                patch.setattr("pal.memory.history_root._protocol_ids",
                              lambda *_: pytest.fail("native restriction scanned Python message parts"))
            smaller = root.restrict_compaction_to_left("run")
        assert len(smaller.message_ids()) < len(captured.message_ids())
        results.append((smaller.cut.turn_count, smaller.cut.intra_messages, smaller.message_ids()))
    assert results[0] == results[1]


def test_native_restriction_without_smaller_cut(native_module, native_root):
    if not getattr(native_module, "HISTORY_COMPACT_RESTRICTION_ENABLED", False):
        pytest.skip("requires native compact restriction")
    root = native_root()
    root.store.append(L1TurnIR("only", (msg(MessageRole.USER, "q", "q"), msg(MessageRole.ASSISTANT, "a", "a")),
                               state=L1TurnState.SETTLED))
    snapshot = root.begin_compact("run", reason="tier limit", include_completed_tail=True)
    with pytest.raises(NoBeneficialCompaction, match="no smaller complete source"):
        root.restrict_compaction_to_left("run")
    assert root.active_run.snapshot is snapshot


def test_native_restriction_uses_upper_median_and_rejects_invalid_floor(native_module, native_root):
    from pal.memory.native_turn_storage import TableCode

    if not getattr(native_module, "HISTORY_COMPACT_RESTRICTION_ENABLED", False):
        pytest.skip("requires native compact restriction")
    root = native_root()
    for i in range(7):
        root.store.append(L1TurnIR(str(i), (msg(MessageRole.USER, "q", f"q{i}"),
            msg(MessageRole.ASSISTANT, "a", f"a{i}")), state=L1TurnState.SETTLED))
    snap = root.begin_compact("run", reason="tier limit", include_completed_tail=True)
    native = root.store._records._native
    pin = snap.native_span._pin
    assert native.restrict_compact_cut(pin, 1, 3)[0] == TableCode.INVALID
    assert native.restrict_compact_cut(pin, 7, 1)[0] == TableCode.INVALID
    # Eligible complete cuts are 1..6. The portable upper median is 4.
    selected = root.restrict_compaction_to_left("run")
    assert (selected.cut.turn_count, selected.cut.intra_messages) == (4, 0)
    root.reset()
    assert native.restrict_compact_cut(pin, 0, 0)[0] == TableCode.STALE
