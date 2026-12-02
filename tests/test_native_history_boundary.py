"""A cold native cut exports exactly its selected message range."""
from dataclasses import replace
import json

import pytest

from pal.llm.ir import MessageRole, MessageState
from pal.memory import native_turn_storage
from pal.memory.history_root import HistoryRoot
from pal.memory.turn_ir import L1TurnIR
from tests.test_native_frozen_span import msg, native_root  # noqa: F401
from tests.test_native_live_bridge import native_module  # noqa: F401


def test_boundary_reads_only_selected_visible_messages(native_module, native_root, monkeypatch):
    if not getattr(native_module, "HISTORY_BOUNDARY_READ_ENABLED", False):
        pytest.skip("requires native boundary reads")
    roots = (HistoryRoot(), native_root())
    left = (msg(MessageRole.USER, "left" * 16000, "l"), msg(MessageRole.ASSISTANT, "answer", "a"))
    initial = L1TurnIR("T", left, metadata={"source": "retained"})
    tail = msg(MessageRole.USER, "right" * 16000, "r")
    draft = msg(MessageRole.ASSISTANT, "draft", "d", state=MessageState.IN_PROGRESS)
    for root in roots:
        root.store.append(initial)
        root.promote(include_active=True)
        root.store.replace(root.store.get("T").append(tail))
        root.store.stream_assistant("T", draft)

    portable, native = roots
    observed = []
    decode = native_turn_storage._decode
    def selected_only(payload):
        observed.append(tuple(m["message_id"] for m in json.loads(payload)["messages"]))
        return decode(payload)
    records = native.store._records
    records._views.clear()
    with monkeypatch.context() as patch:
        patch.setattr(records, "ids", lambda: pytest.fail("copied full native index"))
        patch.setattr(records, "get", lambda *_: pytest.fail("read full native boundary"))
        patch.setattr(native_turn_storage, "_decode", selected_only)
        assert native.left_turns() == portable.left_turns()
        assert native.right_turns() == portable.right_turns()
        assert observed == [("l", "a"), ("r", "d")]
        captured = native.begin_compact("test", reason="capture")
        assert captured.turns == portable.left_turns() and observed[-1] == ("l", "a")
    # A partial projection never acquires full-record cache authority.
    full = native.store.get("T")
    assert full == portable.store.get("T")
    assert native.left_turns()[0] == replace(full, messages=left)


def test_boundary_exhaustion_and_stale_token(native_module, native_root):
    if not getattr(native_module, "HISTORY_BOUNDARY_READ_ENABLED", False):
        pytest.skip("requires native boundary reads")
    root = native_root()
    root.store.append(L1TurnIR("T", (msg(MessageRole.USER, "input", "u"),)))
    port = root.store._records._native
    token = port.lookup("T")[2]
    assert port.read_boundary("T", token, 1, False) == (0, "", None)
    assert port.read_boundary("T", token, 2, True) == (0, "", None)
    assert port.read_boundary("T", token, 0, True)[0] == native_turn_storage.TableCode.INVALID
    root.store.stream_assistant("T", msg(MessageRole.ASSISTANT, "answer", "a"))
    assert port.read_boundary("T", token, 1, True)[0] == native_turn_storage.TableCode.STALE


def test_window_extent_and_ids_match_python_slices(native_module, native_root, monkeypatch):
    if not getattr(native_module, "HISTORY_BOUNDARY_READ_ENABLED", False):
        pytest.skip("requires native index ranges")
    root = native_root()
    ids = tuple(str(i) for i in range(21))
    for identity in ids:
        root.store.append(L1TurnIR(identity, (msg(MessageRole.USER, identity, identity),)))
    records = root.store._records
    monkeypatch.setattr(records, "ids", lambda: pytest.fail("copied full index to select a window"))
    for start in (-(10**100), -23, -7, -1, 0, 2, 20, 21, 23, 10**100):
        for stop in (None, -(10**100), -3, 0, 7, 20, 21, 25, 10**100):
            assert records.id_range(start, stop) == (len(ids), ids[start:stop])
    total, selected = root.store.read_range(-2)
    assert total == len(ids)
    assert tuple(turn.turn_id for turn in selected) == ids[-2:]


def test_promote_complete_active_prefix_without_readback(native_module, native_root, monkeypatch):
    if not getattr(native_module, "HISTORY_SUBMISSION_ENABLED", False):
        pytest.skip("requires native promotion selection")
    portable, native = HistoryRoot(), native_root()
    left = (msg(MessageRole.USER, "q" * 16384, "u"), msg(MessageRole.ASSISTANT, "answer", "a"))
    draft = msg(MessageRole.ASSISTANT, "partial", "d", state=MessageState.IN_PROGRESS)
    for root in (portable, native):
        root.store.append(L1TurnIR("T", left))
        root.store.stream_assistant("T", draft)
    records = native.store._records
    before = records._native.lookup("T")
    records._views.clear()
    with monkeypatch.context() as patch:
        patch.setattr(native.store, "read_range", lambda *_: pytest.fail("promotion exported the boundary turn"))
        patch.setattr(records, "get", lambda *_: pytest.fail("promotion read a full turn"))
        for _ in range(2):
            a, b = portable.promote(include_active=True), native.promote(include_active=True)
            assert (a.turn_count, a.intra_messages, a.revision) == (0, 2, 1)
            assert (b.turn_count, b.intra_messages, b.revision) == (0, 2, 1)
        assert records._native.lookup("T") == before
    assert native.left_turns() == portable.left_turns()
    assert native.right_messages() == portable.right_messages() == (draft,)
