"""A compact's immutable native L proof never re-materializes R or rehashes L."""
from __future__ import annotations

from dataclasses import replace
import pytest

from pal.llm.ir import InstructionScopeIR, LLMMessageIR, MessageRole, TextPartIR
from pal.memory.history_owner import native_history_owner_factory
from pal.memory.history_root import HistoryRoot, LeftChangedSinceCapture
from pal.memory.native_turn_storage import native_turn_table_factory
from pal.memory.turn_ir import L1TurnIR, L1TurnState, L1TurnStore
from tests.test_history_root_authority import _Candidate
from tests.test_native_live_bridge import native_module  # noqa: F401


def msg(role, text, ident, **kwargs):
    return LLMMessageIR(role, (TextPartIR(text),), message_id=ident, **kwargs)


@pytest.fixture
def native_root(native_module):
    if not getattr(native_module, "HISTORY_FROZEN_SPAN_ENABLED", False):
        pytest.skip("native frozen span proof required")
    return lambda: HistoryRoot(L1TurnStore(table_factory=native_turn_table_factory(native_module)),
        owner_factory=native_history_owner_factory(native_module))


def test_native_capture_reads_only_left_and_reuses_exact_pin(native_root, native_module, monkeypatch):
    root = native_root()
    root.store.append(L1TurnIR("L", (msg(MessageRole.USER, "input", "u"), msg(MessageRole.ASSISTANT, "answer", "a")),
        state=L1TurnState.SETTLED))
    root.promote()
    root.begin_right_turn("R", user_message=msg(MessageRole.USER, "x" * 100_000, "r"))
    old_get = root.store._records.get
    reads = []
    def only_left(turn_id):
        assert turn_id == "L"
        reads.append(turn_id)
        return old_get(turn_id)
    with monkeypatch.context() as patch:
        patch.setattr(root.store._records, "get", only_left)
        snapshot = root.begin_compact("run", reason="test")
    assert reads == ([] if getattr(native_module, "HISTORY_FROZEN_SOURCE_ENABLED", False) else ["L"])
    assert snapshot.native_span is not None
    with monkeypatch.context() as patch:
        patch.setattr(root.store._records, "get", lambda *_: pytest.fail("native compact fence read Python history"))
        assert root._snapshot_unchanged(snapshot)
        assert not root.store.validate_frozen_span(replace(snapshot.native_span, whole=0))
        assert not root.store.validate_frozen_span(replace(snapshot.native_span, stamp="forged"))
        assert not root._snapshot_unchanged(replace(snapshot, stamp="forged"))
    root.mark_ready("run", _Candidate("seed"), candidate_id="candidate")
    assert root.commit("run").status == "committed"
    assert root.last_run.snapshot.native_span is None
    assert root.right_messages()[0].text == "x" * 100_000


def test_native_boundary_r_growth_and_same_id_metadata_change(native_root, monkeypatch):
    root = native_root()
    user = msg(MessageRole.USER, "input", "u")
    answer = msg(MessageRole.ASSISTANT, "answer", "a", metadata={"a": 1, "b": 2})
    root.store.append(L1TurnIR("A", (user, answer), state=L1TurnState.ACTIVE))
    root.promote(include_active=True)
    assert root.cut.intra_messages == 2
    snapshot = root.begin_compact("run", reason="test")
    active = root.store.get("A")
    root.store.replace(active.append(msg(MessageRole.USER, "new R only", "tail")))
    with monkeypatch.context() as patch:
        patch.setattr(root.store._records, "get", lambda *_: pytest.fail("native boundary proof read Python history"))
        assert root._snapshot_unchanged(snapshot)
    active = root.store.get("A")
    changed = replace(answer, metadata={"b": 2, "a": 1})
    root.store.replace(replace(active, messages=(user, changed, *active.messages[2:]), revision=active.revision + 1))
    assert not root._snapshot_unchanged(snapshot)
    root.mark_ready("run", _Candidate("seed"), candidate_id="candidate")
    with pytest.raises(LeftChangedSinceCapture):
        root.commit("run")
    retired = root.active_run
    root.reset()
    assert root.active_run is None and retired.snapshot.native_span is None


@pytest.mark.parametrize("native", [False, True])
def test_compact_fence_includes_instruction_scope(native_root, native):
    root = native_root() if native else HistoryRoot()
    instruction = msg(MessageRole.DEVELOPER, "persistent guidance", "d")
    answer = msg(MessageRole.ASSISTANT, "answer", "a")
    root.store.append(L1TurnIR("L", (instruction, answer), state=L1TurnState.SETTLED))
    root.promote()
    snapshot = root.begin_compact("run", reason="test")
    turn = root.store.get("L")
    scoped = replace(instruction, instruction_scope=InstructionScopeIR.NEXT_USER_MESSAGE)
    root.store.replace(replace(turn, messages=(scoped, answer), revision=turn.revision + 1))
    assert not root._snapshot_unchanged(snapshot)


def require_text_source(native_module):
    if not getattr(native_module, "HISTORY_FROZEN_SOURCE_ENABLED", False):
        pytest.skip("native compact text source required")


def test_frozen_source_retains_cut_and_header_without_owner(native_module, native_root, monkeypatch):
    from pal.memory import native_turn_storage
    from pal.memory.turn_ir import left_span_stamp

    require_text_source(native_module)
    root = native_root()
    def source_turn():
        return L1TurnIR("A", (msg(MessageRole.USER, "x", "u"), msg(MessageRole.ASSISTANT, "ok", "a")),
                        state=L1TurnState.ACTIVE, metadata={"kind": "before"}, revision=7)
    root.store.append(source_turn())
    root.promote(include_active=True)
    assert root.cut.intra_messages == 2
    with monkeypatch.context() as patch:
        patch.setattr(native_turn_storage, "_decode", lambda *_: pytest.fail("unexpected compact payload"))
        snapshot = root.begin_compact("run", reason="test")
        assert snapshot.message_ids() == ("u", "a")
        assert snapshot.replay_messages() == ()
        assert snapshot.stamp == left_span_stamp((source_turn(),)) + f"@{root.cut.revision}:{root.cut.cut_id}"
        assert root._snapshot_unchanged(snapshot)
        narrowed = root.restrict_compaction_to_left("run")
        assert narrowed.stamp == snapshot.stamp
    root.store.replace(replace(source_turn().append(msg(MessageRole.USER, "later", "r")), metadata={"kind": "after"}))
    assert root._snapshot_unchanged(snapshot)
    root.reset()
    del root
    # The portable receipt can be read by an archive consumer after its owning
    # session exits. The worker reads the frozen pin for the first time here.
    from concurrent.futures import ThreadPoolExecutor
    with ThreadPoolExecutor(max_workers=1) as archive:
        assert archive.submit(snapshot.message_ids).result() == ("u", "a")
        assert archive.submit(lambda: snapshot.turns).result() == (source_turn(),)
    assert snapshot.turns == (source_turn(),) == narrowed.turns
    assert snapshot.turns is snapshot.turns


@pytest.mark.parametrize("body", ("", "plain", "single'quote", 'double"quote', "both'\"quotes",
                                  "\\newline\n\t\r", "".join(chr(i) for i in range(128))))
def test_native_text_stamp_matches_portable_spelling(native_module, native_root, body, monkeypatch):
    from pal.memory import native_turn_storage
    from pal.memory.turn_ir import left_span_stamp

    require_text_source(native_module)
    root = native_root()
    def record():
        return L1TurnIR("块\n1", (msg(MessageRole.USER, body, "id:1", semantic_kind="文本"),), L1TurnState.SETTLED)
    root.store.append(record())
    root.promote()
    with monkeypatch.context() as patch:
        patch.setattr(native_turn_storage, "_decode", lambda *_: pytest.fail("native text spelling declined"))
        left = root.begin_compact("test", reason="stamp")
    assert left.stamp == left_span_stamp([record()]) + f"@{root.cut.revision}:{root.cut.cut_id}"
    assert left.turns == (record(),)


def test_native_nontext_and_live_alias_preserve_portable_snapshot(native_module, native_root):
    from pal.memory.turn_ir import left_span_stamp

    require_text_source(native_module)
    for held, body in ((True, "plain"), (False, "有中文和\u200b"), (False, "metadata")):
        root = native_root()
        def record():
            return L1TurnIR("left", (msg(MessageRole.USER, body, "u", metadata={"raw": 1} if body == "metadata" else {}),),
                            L1TurnState.SETTLED)
        alias = record() if held else None
        root.store.append(alias or record())
        root.promote()
        source = root.begin_compact("test", reason="spelling")
        assert source.stamp == left_span_stamp((record(),)) + f"@{root.cut.revision}:{root.cut.cut_id}"
        if held:
            assert source.turns[0] is alias
        assert source.turns == (record(),)


def test_frozen_source_rejects_summary_before_materialization(native_module, native_root, monkeypatch):
    from pal.memory import native_turn_storage
    from pal.memory.history_root import NoBeneficialCompaction

    require_text_source(native_module)
    root = native_root()
    root.store.append(L1TurnIR("seed", (msg(MessageRole.ASSISTANT, "summary", "s", semantic_kind="runtime_context_summary"),),
                               L1TurnState.SETTLED))
    root.promote()
    monkeypatch.setattr(native_turn_storage, "_decode", lambda *_: pytest.fail("unexpected compact payload"))
    with pytest.raises(NoBeneficialCompaction) as failure:
        root.begin_compact("run", reason="test")
    assert failure.value.detail == {"run_id": "run", "left_turn_count": 1}
    assert root.active_run is None
    assert root.begin_compact("run", reason="test", allow_summary=True).message_ids() == ("s",)
