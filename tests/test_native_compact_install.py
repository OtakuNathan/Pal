"""Exact native compact replacement and snapshot-owner transfer."""
from dataclasses import replace
from pathlib import Path

import pytest

from pal.execution.native_result_snapshots import SnapshotOp
from pal.llm.ir import MessageRole, MessageState
from pal.memory.history_contracts import TerminalClosed
from pal.memory.history_root import HistoryRoot, SUMMARY_TURN_ID
from pal.memory.turn_ir import L1TurnIR, L1TurnState
from pal.shared.result_snapshot import NativeHistoryReferenceFacts
from tests.test_history_root_authority import _Candidate
from tests.test_native_frozen_span import msg, native_root  # noqa: F401
from tests.test_native_live_bridge import native_module  # noqa: F401
from tests.test_native_result_snapshots import stores  # noqa: F401
from tests.test_result_snapshots import result_turn


def root_with_install(native_module, native_root):
    if not getattr(native_module, "HISTORY_COMPACT_INSTALL_ENABLED", False):
        pytest.skip("native compact install required")
    return native_root()


def forbid(*args, **kwargs):
    pytest.fail("compact installation read or rebuilt Python history")


def test_native_compact_bulk_reference_retention(native_module, native_root, stores, monkeypatch):
    if not getattr(native_module, "HISTORY_REFERENCE_BATCH_ENABLED", False):
        pytest.skip("native history reference batch required")
    root = root_with_install(native_module, native_root)
    _, snapshots = stores
    snapshots.bind_history(root.store)
    keep, drop, tail = (snapshots.capture(label, call_id=label, lifetime="s")
                        for label in ("keep", "drop", "tail"))
    root.store.append(result_turn(keep, "keep"))
    root.store.append(result_turn(drop, "drop"))
    root.promote()
    root.begin_right_turn("R", user_message=msg(MessageRole.USER, "right", "r",
        metadata={"result_snapshots": [tail.to_dict()]}))
    snapshots.finish_references((keep, drop, tail))
    root.begin_compact("run", reason="test")
    candidate = _Candidate("seed")
    candidate.payload["result_snapshots"] = [keep.to_dict()]
    root.mark_ready("run", candidate, candidate_id="candidate")
    records = root.store._records
    token = records._native.lookup("R")[2]
    old_right = root.store.get("R")
    ops = []
    write = snapshots._write
    def track(op, payload=None):
        ops.append(op)
        return write(op, payload)
    with monkeypatch.context() as patch:
        patch.setattr(records, "get", forbid)
        patch.setattr(records, "prepare", forbid)
        patch.setattr(NativeHistoryReferenceFacts, "materialize", forbid)
        patch.setattr(snapshots, "_write", track)
        assert root.commit("run").status == "committed"
    assert ops.count(SnapshotOp.VALIDATE_HISTORY_BATCH) == 1
    assert ops.count(SnapshotOp.TRANSFER_HISTORY_BATCH) == 1
    assert records._native.lookup("R")[2] == token
    assert root.store.get("R") is old_right
    assert tuple(turn.turn_id for turn in root.all_turns()) == (SUMMARY_TURN_ID, "R")
    assert Path(keep.path).read_text() == "keep"
    assert not Path(drop.path).exists()
    assert Path(tail.path).read_text() == "tail"


def test_native_compact_active_boundary_round_parity(native_module, native_root, monkeypatch):
    native = root_with_install(native_module, native_root)
    portable = HistoryRoot()
    for root in (native, portable):
        root.store.append(L1TurnIR("A", (msg(MessageRole.USER, "input", "u"),
            msg(MessageRole.ASSISTANT, "answer", "a")), state=L1TurnState.ACTIVE))
        root.promote(include_active=True)
        root.begin_compact("run", reason="test")
        root.store.replace(root.store.get("A").append(msg(MessageRole.USER, "new R", "tail")))
        root.store.stream_assistant("A", msg(MessageRole.ASSISTANT, "draft", "d",
                                             state=MessageState.IN_PROGRESS))
        root.mark_ready("run", _Candidate("seed"), candidate_id="candidate")
        assert root.store.has_open_round("A")
    before = native.store.get("A")
    with monkeypatch.context() as patch:
        patch.setattr(native.store._records, "get", forbid)
        patch.setattr(native.store._records, "prepare", forbid)
        assert native.commit("run").status == "committed"
    assert portable.commit("run").status == "committed"
    assert not native.store.has_open_round("A")
    assert native.store.get("A") == portable.store.get("A")
    assert native.store.get("A").revision == before.revision + 1
    assert tuple(m.message_id for m in native.store.get("A").messages) == ("tail", "d")
    updated = msg(MessageRole.ASSISTANT, "draft now complete", "d", state=MessageState.COMPLETE)
    for root in (native, portable):
        root.store.stream_assistant("A", updated)
    assert native.store.get("A") == portable.store.get("A")


def ready_root(root):
    root.store.append(L1TurnIR("L", (msg(MessageRole.USER, "input", "u"),
        msg(MessageRole.ASSISTANT, "answer", "a")), state=L1TurnState.SETTLED))
    root.promote()
    root.begin_right_turn("R", user_message=msg(MessageRole.USER, "right", "r"))
    root.begin_compact("run", reason="test")
    root.mark_ready("run", _Candidate("seed"), candidate_id="candidate")
    return root


def test_native_compact_legacy_listener_uses_explicit_compatibility(native_module, native_root, monkeypatch):
    root = ready_root(root_with_install(native_module, native_root))
    seen = []
    root.store.add_change_listener(lambda old, new: seen.append((old, new)))
    before = root.all_turns()
    with monkeypatch.context() as patch:
        patch.setattr(root.store._records, "prepare_compact_install", forbid)
        assert root.commit("run").status == "committed"
    assert seen == [(before, root.all_turns())]


def test_native_compact_cancelled_during_bulk_validation_is_atomic(native_module, native_root, monkeypatch):
    root = ready_root(root_with_install(native_module, native_root))
    before, cut = root.all_turns(), root.cut
    seen = []
    def terminal(facts):
        assert facts.retired == ("L",)
        root.close_run("run", cancelled=True, reason="validator won")
    root.store.add_change_listener(forbid, validate=forbid,
        validate_replacement_references=terminal, changed_replacement_references=seen.append)
    with monkeypatch.context() as patch:
        patch.setattr(root.store._records, "prepare", forbid)
        with pytest.raises(TerminalClosed):
            root.commit("run")
    assert not seen
    assert root.all_turns() == before and root.cut == cut
    root.store.remove_change_listener(forbid)
    root.begin_compact("new", reason="retry")
    root.mark_ready("new", _Candidate("fresh"), candidate_id="next")
    assert root.commit("new").status == "committed"


@pytest.mark.parametrize("with_draft", [False, True])
def test_native_compact_reused_seed_and_whole_right_round(native_module, native_root, stores, monkeypatch, with_draft):
    root = root_with_install(native_module, native_root)
    _, snapshots = stores
    snapshots.bind_history(root.store)
    earlier = snapshots.capture("prior continuity", call_id="prior", lifetime="s")
    root.store.append(result_turn(earlier, "original"))
    root.promote()
    root.begin_compact("prior", reason="initial")
    candidate = _Candidate("prior seed")
    candidate.payload["result_snapshots"] = [earlier.to_dict()]
    root.mark_ready("prior", candidate, candidate_id="prior candidate")
    assert root.commit("prior").status == "committed"
    snapshots.finish_references((earlier,))
    assert Path(earlier.path).exists()
    # The summary itself is retired by replacement, not the reused identity.
    root.begin_compact("next", reason="replacement", allow_summary=True)
    root.begin_right_turn("R", user_message=msg(MessageRole.USER, "right", "r"))
    if with_draft:
        root.store.stream_assistant("R", msg(MessageRole.ASSISTANT, "partial", "d",
                                             state=MessageState.IN_PROGRESS))
    records = root.store._records
    before = root.store.get("R")
    token = records._native.lookup("R")[2]
    root.mark_ready("next", _Candidate("replacement seed"), candidate_id="new")
    with monkeypatch.context() as patch:
        patch.setattr(records, "get", forbid)
        patch.setattr(records, "prepare", forbid)
        patch.setattr(NativeHistoryReferenceFacts, "materialize", forbid)
        assert root.commit("next").status == "committed"
    assert not Path(earlier.path).exists()
    assert tuple(t.turn_id for t in root.all_turns()) == (SUMMARY_TURN_ID, "R")
    if with_draft:
        assert root.store.get("R") == replace(before, revision=before.revision + 1)
        assert records._native.lookup("R")[2] != token
        assert not root.store.has_open_round("R")
    else:
        assert root.store.get("R") is before
        assert records._native.lookup("R")[2] == token


def test_compact_prunes_only_dead_conversation_timestamps(native_module, native_root, monkeypatch):
    from pal.memory.contracts import L2Entry
    from pal.memory.service import InMemoryL1Store, MemoryService

    if not getattr(native_module, "HISTORY_CONVERSATION_MEMBERSHIP_ENABLED", False):
        pytest.skip("native conversation membership required")
    native = root_with_install(native_module, native_root)
    for root in (HistoryRoot(), native):
        memory = MemoryService(l1_store=InMemoryL1Store(root.store))
        memory._history_root = root
        root.store.append(L1TurnIR("L", (msg(MessageRole.USER, "old", "same"),
            msg(MessageRole.ASSISTANT, "closed", "a")), state=L1TurnState.SETTLED))
        root.promote()
        memory.begin_left_compaction("run", reason="test")
        root.store.append(L1TurnIR("empty", ()))
        memory.begin_l1_turn("R", user_message=msg(MessageRole.USER, "right", "u"),
                             metadata={"conversation_tracking": True})
        draft = msg(MessageRole.ASSISTANT, "draft", "same", state=MessageState.IN_PROGRESS)
        owned = root.store.conversation_stamps_owned
        with monkeypatch.context() as patch:
            clock = iter(("first",))
            patch.setattr("pal.memory.service.utc_now", lambda: next(clock))
            memory.stream_l1_assistant("R", replace(draft, metadata={"conversation_timestamp": "first"}) if owned else draft)
            memory.stream_l1_assistant("R", replace(draft, metadata={"conversation_timestamp": "late"}))
        if not owned:
            memory._conversation_turns.update(("L", "empty", "absent"))
            memory._conversation_times.update({("L", "same"): "old", ("R", "absent"): "old"})
        seed = L2Entry(entry_id="seed", kind="summary", scope="session", title="s", summary="s", rendered="s")
        with monkeypatch.context() as patch:
            if root is native:
                # Install can read the new seed. Pruning must never request R or the full table.
                read = root.store._records.get
                patch.setattr(root.store._records, "get", lambda identity: forbid() if identity in {"R", "empty"} else read(identity))
            assert memory.compact_left("run", seed).status == "committed"
        assert memory._conversation_turns == (set() if owned else {"R"})
        assert memory._conversation_times == ({} if owned else {("R", "same"): "first"})
        assert root.store.message("R", "same").metadata["conversation_timestamp"] == "first"


def test_conversation_read_error_preserves_commit_and_timestamp_cache(native_module, native_root, monkeypatch):
    from pal.memory.contracts import L2Entry
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.turn_storage import L1TurnProtocolError

    for root in (ready_root(HistoryRoot()), ready_root(root_with_install(native_module, native_root))):
        memory = MemoryService(l1_store=InMemoryL1Store(root.store))
        memory._history_root = root
        owned = root.store.conversation_stamps_owned
        if not owned:
            memory._conversation_turns.update(("L", "R"))
        seed = L2Entry(entry_id="seed", kind="summary", scope="session", title="s", summary="s", rendered="s")
        callbacks = []

        def rejected(keys):
            raise L1TurnProtocolError("membership receipt refused")

        with monkeypatch.context() as patch:
            patch.setattr(root.store, "conversation_membership", rejected)
            outcome = memory.compact_left("run", seed, candidate_id="candidate", after_commit=lambda: callbacks.append(1))
        assert outcome.status == "committed"
        assert memory.context_epoch == 1 and callbacks == [1]
        if owned:
            assert "membership receipt refused" not in outcome.detail
            assert not memory.failed_retirements and not memory._conversation_turns
        else:
            assert "membership receipt refused" in outcome.detail
            assert memory.failed_retirements == [seed]
            assert memory._conversation_turns == {"L", "R"}
        assert memory.compact_left("run", seed, candidate_id="candidate").replayed
        assert memory._conversation_turns == (set() if owned else {"R"})


def test_compact_reference_reads_match_portable_across_seed_and_drafts(native_module, native_root, monkeypatch):
    from tests.legacy_host.artifact_lease import live_artifact_ids
    from tests.legacy_host.compaction_operation import current_l1_result_ids
    from pal.llm.ir import ArtifactRefPartIR, LLMMessageIR
    from pal.shared.tool_protocol import ToolResultIR, new_tool_call

    if not getattr(native_module, "HISTORY_COMPACT_REFERENCES_ENABLED", False):
        pytest.skip("native compact reference reads required")

    def closed(identity, artifact):
        return L1TurnIR(identity, (
            LLMMessageIR(MessageRole.USER, (ArtifactRefPartIR(artifact),), message_id="u"),
            LLMMessageIR(MessageRole.ASSISTANT, (new_tool_call(identity, "tool"),), message_id="a"),
            LLMMessageIR(MessageRole.TOOL, (ToolResultIR(call_id=identity, name="tool", content="result", ok=False),),
                         message_id="result"),
        ), L1TurnState.SETTLED, metadata={"prompt_context_state": {"excluded": ["result"]},
                                         "compact_retained_result_refs": ("shared", identity)})

    native = root_with_install(native_module, native_root)
    for root in (HistoryRoot(), native):
        root.store.append(closed("left", " retired "))
        root.promote()
        root.begin_compact("run", reason="test")
        root.store.append(closed("right", "\u3000live\u0085"))
        root.store.begin("stream", user_message=LLMMessageIR(MessageRole.USER, (
            ArtifactRefPartIR(" unavailable:missing "), ArtifactRefPartIR("active")), message_id="hidden"))
        draft = msg(MessageRole.ASSISTANT, "streaming", "draft")
        root.store.stream_assistant("stream", draft)

        def references():
            with monkeypatch.context() as patch:
                if root is native:
                    patch.setattr(type(root.store), "turns", property(forbid))
                    patch.setattr(root.store._records, "get", forbid)
                return current_l1_result_ids(root.store), set(live_artifact_ids(root.store))

        assert references() == (("left", "shared", "right"), {"retired", "live", "active"})
        active = root.store.get("stream")
        root.store.replace(replace(active, revision=active.revision + 1,
                                   messages=(replace(active.messages[0], parts=(ArtifactRefPartIR("updated"),)), draft)))
        assert references()[1] == {"retired", "live", "updated"}
        candidate = _Candidate("summary")
        candidate.payload["retained_result_refs"] = ["shared", "from-seed", "shared"]
        root.mark_ready("run", candidate, candidate_id="summary")
        assert root.commit("run").status == "committed"
        assert references() == (("shared", "from-seed", "right"), {"live", "updated"})


def test_compact_result_legacy_fields_preserve_python_order_and_errors(native_module, native_root, monkeypatch):
    from concurrent.futures import ThreadPoolExecutor
    from tests.legacy_host.compaction_operation import current_l1_result_ids
    from pal.memory.native_turn_storage import NativeTurnTableError, TableCode

    if not getattr(native_module, "HISTORY_COMPACT_REFERENCES_ENABLED", False):
        pytest.skip("native compact reference reads required")
    stores = (HistoryRoot().store, native_root().store)
    fields = (("a",), "界a", (True, 1, None, {"inner": ["x"]}, ("y",)),
              {"obsolete": False}, ("1", "obsolete", "z", "界"), False)
    for store in stores:
        for i, field in enumerate(fields):
            store.append(L1TurnIR(str(i), (), metadata={"compact_retained_result_refs": field}))
    expected = current_l1_result_ids(stores[0])
    assert expected == ("a", "界", "True", "1", "None", "{'inner': ('x',)}", "('y',)", "obsolete", "z")
    with monkeypatch.context() as patch:
        patch.setattr(stores[1]._records, "get", forbid)
        assert current_l1_result_ids(stores[1]) == expected
        with ThreadPoolExecutor(max_workers=1) as pool, pytest.raises(NativeTurnTableError) as error:
            pool.submit(current_l1_result_ids, stores[1]).result()
        assert error.value.code is TableCode.WRONG_OWNER
    for store in stores:
        store.append(L1TurnIR("invalid", (), metadata={"compact_retained_result_refs": 2}))
        with pytest.raises(TypeError, match="iterable"):
            current_l1_result_ids(store)
