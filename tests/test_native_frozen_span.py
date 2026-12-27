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


@pytest.mark.parametrize("native", [False, True])
def test_native_compact_input_follows_frozen_cut_even_when_right_reuses_an_id(native, native_module, monkeypatch):
    from types import SimpleNamespace
    from pal.llm.history_projection import HistoryProjection
    from pal.memory.service import MemoryService, InMemoryL1Store
    from tests.test_model_compaction_strategies import request

    memory = (MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=native_turn_table_factory(native_module))),
                            history_owner_factory=native_history_owner_factory(native_module)) if native else MemoryService())
    root = memory.history_root
    root.store.append(L1TurnIR("first", (msg(MessageRole.USER, "captured", "shared"),), L1TurnState.SETTLED))
    root.promote()
    root.store.append(L1TurnIR("active", (msg(MessageRole.USER, "also captured", "u2"),
        msg(MessageRole.ASSISTANT, "closed", "a2"), msg(MessageRole.USER, "pending R", "shared"))))
    cut = memory.begin_left_compaction("run", reason="test", include_completed_tail=True)
    assert cut.cut.intra_messages == 2 and root.cut.intra_messages == 0
    original = root.store.get("first")
    root.store.replace(replace(original, messages=(msg(MessageRole.USER, "live replacement", "shared"),),
                               revision=original.revision + 1))
    monkeypatch.setattr(root, "all_turns", lambda: pytest.fail("read live L to prepare frozen compact input"))
    direct = bool(native and getattr(native_module, "HISTORY_FROZEN_COMPACT_INPUT_ENABLED", False))
    if direct:
        from pal.memory.native_submission import NativeFrozenSource
        monkeypatch.setattr(NativeFrozenSource, "materialize", lambda *_: pytest.fail("reread frozen turns"))
    projection = HistoryProjection(None, [], lambda messages, **_: messages,
        lambda _: {"capabilities": {"_pal_native_direct_projection": direct}}, native_settled_projection=direct)
    source = projection.prepare_compaction_source(memory, SimpleNamespace(), cut,
        logical_scope_id="pal:resident", preferred_endpoint_id="endpoint", preferred_model_id="model",
        active_turn_id="active", strategy="openai_responses", build_request=lambda *_: request())
    assert [m.text for m in source.replay_request.messages] == ["captured", "also captured", "closed"]
    assert [m.text for m in source.next_request.messages] == ["pending R"]
    assert not root._snapshot_unchanged(cut)


@pytest.mark.parametrize("artifact_side", ["L", "R"])
def test_compact_runs_artifact_facade_only_for_side_requiring_exposure(native_module, native_root, artifact_side):
    from types import SimpleNamespace
    from pal.llm.history_projection import HistoryProjection
    from pal.llm.ir import ArtifactRefPartIR, NativeRightMessages
    from tests.test_model_compaction_strategies import request

    if not getattr(native_module, "HISTORY_COMPACT_SUCCESSOR_ENABLED", False):
        pytest.skip("native compact successor required")
    root = native_root()
    artifact = LLMMessageIR(MessageRole.USER, (ArtifactRefPartIR("file"),), message_id="artifact")
    ordinary = msg(MessageRole.USER, "ordinary", "plain")
    exposed = replace(artifact, parts=(TextPartIR("plugin exposure"),))
    root.store.append(L1TurnIR("L", (artifact if artifact_side == "L" else ordinary,), L1TurnState.SETTLED))
    root.promote()
    cut = root.begin_compact("run", reason="test")
    root.begin_right_turn("R", user_message=artifact if artifact_side == "R" else ordinary)
    calls = []
    def project(messages, *, turn_id, artifact_scope_key, capabilities):
        calls.append((turn_id, artifact_scope_key))
        assert messages == [artifact]
        return [exposed]
    projection = HistoryProjection(None, [], project, lambda _: {"capabilities": {"_pal_native_direct_projection": True}},
                                   native_settled_projection=True)
    result = projection.prepare_compaction_source(SimpleNamespace(history_root=root), None, cut,
        logical_scope_id="scope", preferred_endpoint_id="ep", preferred_model_id="m",
        active_turn_id="R", strategy="openai_responses", build_request=lambda *_: request())
    assert calls == [(artifact_side, "scope")]
    for side, projected in (("L", result.replay_request), ("R", result.next_request)):
        assert isinstance(projected.messages, NativeRightMessages) == (side != artifact_side)
        assert tuple(projected.messages) == (exposed if side == artifact_side else ordinary,)


@pytest.mark.parametrize("case", ["empty", "front", "middle", "end"])
def test_compact_successor_pins_filtered_right_and_splices_checked_seed(case, native_module, native_root, monkeypatch):
    from pal.llm.ir import NativeRightMessages, ReplayEnvelope, WireShape
    from pal.memory.native_turn_storage import NativeTurnTableError, TableCode

    if not getattr(native_module, "HISTORY_COMPACT_SUCCESSOR_ENABLED", False):
        pytest.skip("native compact successor required")
    root = native_root()
    root.store.append(L1TurnIR("L", (msg(MessageRole.USER, "source", "shared"),), L1TurnState.SETTLED))
    root.promote()
    proof = root.begin_compact("run", reason="test").native_span
    system = msg(MessageRole.SYSTEM, "current system", "s")
    developer = msg(MessageRole.DEVELOPER, "current developer", "d")
    scoped = msg(MessageRole.DEVELOPER, "one turn", "once", instruction_scope=InstructionScopeIR.NEXT_USER_MESSAGE)
    user = msg(MessageRole.USER, "first", "shared", metadata={"conversation_timestamp": "local"})
    later = msg(MessageRole.USER, "later", "shared", semantic_kind="runtime_context_summary")
    omitted = msg(MessageRole.USER, "omitted", "x")
    stable = (system,) if case in {"middle", "end"} else ()
    if case == "middle":
        root.store.append(L1TurnIR("R1", (developer, user, scoped, omitted), L1TurnState.SETTLED,
                                   metadata={"prompt_context_state": {"excluded": ["x"]}}))
        root.store.append(L1TurnIR("R2", (developer, later), L1TurnState.SETTLED))
        expected = (system, developer, user, developer, later)
    elif case == "front":
        root.store.append(L1TurnIR("R", (user,), L1TurnState.SETTLED))
        expected = (user,)
    elif case == "end":
        root.store.append(L1TurnIR("R", (developer,), L1TurnState.SETTLED))
        expected = (system, developer)
    else:
        expected = ()

    with monkeypatch.context() as patch:
        patch.setattr(root.store._records, "get", lambda *_: pytest.fail("read Python R during projection"))
        pending = root.store.project_compact_successor(proof, stable)
        assert isinstance(pending, NativeRightMessages) and not pending.materialized
    root.reset()
    assert pending.message_ids() == tuple(m.message_id for m in expected)
    replay = ReplayEnvelope(WireShape.OPENAI_RESPONSE, "ep", "model", {
        "_pal_compaction": {"version": 1, "origin": "test"},
        "output": [{"type": "compaction", "encrypted_content": "opaque"}]})
    seed = LLMMessageIR(MessageRole.ASSISTANT, message_id="seed", semantic_kind="conversation_continuity", replay=replay)
    with pytest.raises(NativeTurnTableError) as failure:
        pending.batch.insert_seed(replace(seed, replay=replace(replay, payload={"output": []})))
    assert failure.value.code == TableCode.SCHEMA
    with monkeypatch.context() as hot:
        hot.setattr(NativeRightMessages, "_materialize", lambda *_: pytest.fail("seed insertion read Python R"))
        joined = pending.batch.insert_seed(seed)
        assert not joined.materialized and joined.batch.facts.has_native_window
    index = next((i for i, m in enumerate(expected) if m.role not in (MessageRole.SYSTEM, MessageRole.DEVELOPER)), len(expected))
    assert tuple(joined) == (*expected[:index], seed, *expected[index:])
    assert tuple(pending) == expected
    with pytest.raises(NativeTurnTableError) as foreign:
        native_root().store.project_compact_successor(proof, stable)
    assert foreign.value.code == TableCode.INVALID


@pytest.mark.parametrize("window", [False, True])
def test_frozen_compact_projects_continuity_like_portable_after_retirement(native_root, native_module, window):
    from pal.llm.ir import ReplayEnvelope, WireShape
    from pal.llm.serde import message_to_payload
    from pal.memory.continuity import Continuity, SUMMARY_CONTEXT_KEY
    if not getattr(native_module, "HISTORY_FROZEN_COMPACT_INPUT_ENABLED", False):
        pytest.skip("frozen compact projection required")
    root = native_root()
    seed = (LLMMessageIR(MessageRole.ASSISTANT, message_id="seed", semantic_kind="runtime_context_summary",
        replay=ReplayEnvelope(WireShape.OPENAI_RESPONSE, "ep", "m", {"_pal_compaction": {"version": 1, "origin": "x"},
            "output": [{"type": "compaction", "encrypted_content": "opaque"}]})) if window else
        msg(MessageRole.USER, "\u3000进度\x1c", "seed", semantic_kind="runtime_context_summary"))
    old = msg(MessageRole.DEVELOPER, "old", "old", metadata={"pal_authored": True}, semantic_kind="pal_prompt_context")
    ref = msg(MessageRole.USER, "dup", "dup", metadata={"pal_authored": True, "context_key": SUMMARY_CONTEXT_KEY}, semantic_kind="pal_prompt_context")
    user = msg(MessageRole.USER, "live", "u", metadata={"conversation_timestamp": "old"})
    scoped = msg(MessageRole.SYSTEM, "one turn", "once", instruction_scope=InstructionScopeIR.NEXT_USER_MESSAGE)
    stable = msg(MessageRole.SYSTEM, "frozen", "s")
    root.store.append(L1TurnIR("A", (seed, old, ref, scoped, user), L1TurnState.SETTLED,
        metadata={"prompt_context_state": {"stable": [message_to_payload(stable)]}}))
    root.promote()
    snapshot = root.begin_compact("cut", reason="test")
    source = snapshot.native_source
    assert source is not None
    root.reset()
    # Cold coverage counts visible records. Neither mode may resurrect a
    # superseded prompt, the summary reference or a one-turn instruction.
    for preamble, full_cut in (((), True), ((replace(stable, parts=(TextPartIR("new"),)),), False)):
        view = source.project_compact_input(preamble, full_cut)
        assert view is not None and not view.materialized and source._turns is None
        assert view.batch.facts.has_native_window == window
        assert view.message_ids() == ("s", "continuity:seed", "u")
        assert tuple(view) == (stable, Continuity.from_message(seed, {}).standalone_message(), user)
        assert source._turns is None


def test_unanchored_semantic_compact_appends_instruction_to_full_frozen_cut(native_module, monkeypatch):
    import asyncio
    from types import SimpleNamespace
    from pal.llm.compaction_engine import CompactionClockKind, CompactionEngine
    from pal.llm.history_projection import HistoryProjection
    from pal.llm.ir import NativeRightMessages
    from pal.llm.resident_compaction import PalCompactionPolicy
    from pal.memory import service
    from pal.memory.native_submission import NativeFrozenSource
    from tests.test_model_compaction_strategies import request
    from tests.test_runtime_compaction import _valid_pal_payload
    from tests.test_two_segment_executor_flow import _ScriptedLLM, _Transport
    if not getattr(native_module, "HISTORY_FROZEN_COMPACT_INPUT_ENABLED", False):
        pytest.skip("frozen compact projection required")
    memory = service.MemoryService(l1_store=service.InMemoryL1Store(L1TurnStore(table_factory=native_turn_table_factory(native_module))),
        history_owner_factory=native_history_owner_factory(native_module))
    root = memory.history_root
    u = msg(MessageRole.USER, "remember this", "u")
    root.store.append(L1TurnIR("L", (u,), L1TurnState.SETTLED))
    root.promote()
    cut = root.begin_compact("cut", reason="test")
    root.begin_right_turn("R", user_message=msg(MessageRole.USER, "future", "r"))
    proj = HistoryProjection(None, [], lambda messages, **_: messages,
        lambda _: {"capabilities": {"_pal_native_direct_projection": True}, "endpoint_id": "ep", "model_id": "m",
                   "wire_shape": "openai_response"}, native_settled_projection=True)
    shell = request(msg(MessageRole.SYSTEM, "instructions", "s"))
    def source(**options):
        return proj.prepare_compaction_source(memory, SimpleNamespace(), cut, logical_scope_id="pal:resident",
            preferred_endpoint_id="ep", preferred_model_id="m", active_turn_id="R", strategy="semantic_checkpoint",
            build_request=lambda *_: shell, **options)
    def forbidden(*args):
        pytest.fail("read full frozen compact body")
    monkeypatch.setattr(NativeFrozenSource, "materialize", forbidden)
    monkeypatch.setattr(service, "_transcript_from_turn", forbidden)
    assert source(require_warm_anchor=True).replay_request is None
    selected = source()
    assert selected.dialect == "frozen_history"
    assert isinstance(selected.replay_request.messages, NativeRightMessages)
    snap = memory.capture_compaction(cut, target_input_budget=8192, reserved_output_tokens=512,
        clock_kind=CompactionClockKind.USER_TURN, clock_value=1, replay_request=selected.replay_request,
        replay_wire_shape=selected.wire_shape, replay_dialect=selected.dialect)
    engine = CompactionEngine(PalCompactionPolicy(), max_attempts=1)
    scripted = _ScriptedLLM(_valid_pal_payload("summary"))
    with monkeypatch.context() as patch:
        patch.setattr(NativeRightMessages, "_materialize", forbidden)
        guarded = asyncio.run(engine.run(snap, llm_runtime=_Transport(scripted), replay_guard=lambda: True))
        assert guarded.status == "hot_cache_unavailable" and not scripted.requests
        result = asyncio.run(engine.run(snap, llm_runtime=_Transport(scripted)))
        assert result.status == "candidate", result.failures
        sent, = scripted.requests
        assert sent.messages.batch is selected.replay_request.messages.batch
        assert sent.message_ids()[:-1] == ("s", "u")
        assert sent.messages.tail[0].semantic_kind == "memory_compaction_request"
        assert sent.metadata.get("model_hooks_already_applied") is None
    assert tuple(sent.messages)[:-1] == (*shell.messages, u)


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


@pytest.mark.parametrize("strategy", ["openai_responses", "semantic_checkpoint"])
def test_compact_candidate_uses_only_frozen_reference_index(native_module, monkeypatch, strategy):
    import asyncio
    import json
    from pal.llm import compaction_engine
    from pal.llm.compaction_engine import CompactionClockKind, CompactionEngine
    from pal.llm.native_compact_policy import bind_native_compaction_policy
    from pal.llm.resident_compaction import PalCompactionPolicy
    from pal.memory import service
    from pal.shared.result_snapshot import ResultSnapshotRef
    from pal.shared.tool_protocol import ToolResultIR, new_tool_call
    from tests.test_model_compaction_strategies import request, runtime
    from tests.test_runtime_compaction import _valid_pal_payload
    from tests.test_two_segment_executor_flow import _ScriptedLLM, _Transport

    if not getattr(native_module, "HISTORY_FROZEN_COMPACT_REFS_ENABLED", False):
        pytest.skip("native frozen compact reference reader required")
    first = ResultSnapshotRef("ref", "/first", "digest", 2)
    final = replace(first, path="/final")
    expired = replace(first, snapshot_id="expired")
    legacy = replace(first, snapshot_id="legacy")
    right = replace(first, snapshot_id="right")
    messages = (
        msg(MessageRole.USER, "history", "u", metadata={"result_snapshots": [first.to_dict()]}),
        msg(MessageRole.DEVELOPER, "one round", "d", semantic_kind="pal_prompt_context",
            metadata={"pal_authored": True, "result_snapshots": [expired.to_dict()]}),
        LLMMessageIR(MessageRole.ASSISTANT, (new_tool_call("c", "read", {}),), message_id="c"),
        LLMMessageIR(MessageRole.TOOL, (ToolResultIR("c", "read", "complete", snapshot_refs=(final,)),), message_id="t",
                     metadata={"_pal_result_state": {"snapshot_refs": [right.to_dict()]}}),
        msg(MessageRole.ASSISTANT, "done", "a", metadata={"_pal_result_state": {"snapshot_refs": [legacy.to_dict()]}}),
    )
    replay = request(*(m for m in messages if m.message_id != "d"))

    def run(native):
        memory = service.MemoryService(l1_store=service.InMemoryL1Store(L1TurnStore(table_factory=native_turn_table_factory(native_module))),
            history_owner_factory=native_history_owner_factory(native_module)) if native else service.MemoryService()
        root = memory.history_root
        root.store.append(L1TurnIR("A", messages))
        root.promote(include_active=True)
        root.store.replace(root.store.get("A").append(msg(MessageRole.USER, "later", "R",
            metadata={"result_snapshots": [right.to_dict()]})))
        left = memory.begin_left_compaction("run", reason="test")
        assert left.cut.intra_messages == len(messages)
        raw = json.loads(_valid_pal_payload("summary"))
        raw["retained_result_refs"] = ["ref", "legacy"]
        llm = _ScriptedLLM(json.dumps(raw))
        rt = runtime()[0] if strategy == "openai_responses" else _Transport(llm)
        with monkeypatch.context() as patch:
            if native:
                patch.setattr(service, "_transcript_from_turn", lambda *_: pytest.fail("read full frozen L transcript"))
                patch.setattr(compaction_engine, "build_compaction_units", lambda *_: pytest.fail("rendered unused transcript"))
            snap = memory.capture_compaction(left, target_input_budget=8192, reserved_output_tokens=512,
                clock_kind=CompactionClockKind.USER_TURN, clock_value=1, replay_request=replay, replay_wire_shape="openai_response",
                metadata={"compaction_strategy": strategy, "compact_source_ids": left.message_ids()})
            policy = bind_native_compaction_policy(native_module) if native else PalCompactionPolicy()
            result = asyncio.run(CompactionEngine(policy, max_attempts=1).run(snap, llm_runtime=rt))
            assert result.status == "candidate", result.failures
            refs = result.summary_entry.payload["result_snapshots"]
            assert [ref["snapshot_id"] for ref in refs] == (["ref", "expired", "legacy"] if strategy == "openai_responses" else ["ref", "legacy"])
            assert refs[0]["path"] == "/final"
        root.reset()
        assert isinstance(snap.memory_items, tuple)
        return refs, snap.memory_items, llm.requests[0].messages[-1].text if llm.requests else ""

    assert run(True) == run(False)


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


@pytest.fixture
def mixed_root(native_module, native_root):
    if not getattr(native_module, "HISTORY_MIXED_SOURCE_ENABLED", False):
        pytest.skip("native mixed compact source required")
    return native_root()


def test_mixed_cut_only_spells_exceptional_messages(mixed_root, monkeypatch):
    from pal.llm.ir import ReplayEnvelope, WireShape
    from pal.memory import native_turn_storage
    from pal.memory.turn_ir import left_span_stamp
    from pal.shared.tool_protocol import ToolResultIR, new_tool_call

    def records():
        marker = ReplayEnvelope(WireShape.OPENAI_RESPONSE, "endpoint", "model", {"_pal_compaction": []})
        return (
            L1TurnIR("plain", (msg(MessageRole.USER, "x" * 4096, "u"),), L1TurnState.SETTLED),
            L1TurnIR("unicode", (msg(MessageRole.USER, "'双引号\"\x00\u0085\u200b🐔\U000e0001", "中\n文",
                metadata={"有序": [None, False, {"x\u00a0": [2**63]}], "x": -7}),), L1TurnState.SETTLED),
            L1TurnIR("calls", (LLMMessageIR(MessageRole.ASSISTANT, (new_tool_call("c", "lookup", {"key": "值"}),), message_id="call"),
                LLMMessageIR(MessageRole.TOOL, (ToolResultIR("c", "lookup", "ok"),), message_id="result")), L1TurnState.SETTLED),
            L1TurnIR("tail", (msg(MessageRole.USER, "1", "f", metadata={"float": -0.0}),
                msg(MessageRole.ASSISTANT, "answer", "replay", replay=marker)), L1TurnState.ACTIVE))
    root = mixed_root
    for record in records():
        root.store.append(record)
    del record
    root.promote(include_active=True)
    portable = records()
    assert root.cut.intra_messages == 2
    calls = []
    digest = native_turn_storage.left_message_digest
    def observe(message):
        calls.append(message.message_id)
        return digest(message)
    with monkeypatch.context() as patch:
        patch.setattr(native_turn_storage, "left_message_digest", observe)
        patch.setattr(native_turn_storage, "_decode", lambda *_: pytest.fail("decoded an unrelated full turn"))
        left = root.begin_compact("mix", reason="mixed")
        assert calls == ["call", "result", "f", "replay"]
        assert left.stamp == left_span_stamp(portable) + f"@{root.cut.revision}:{root.cut.cut_id}"
        assert left.message_ids() == tuple(m.message_id for t in portable for m in t.messages)
        assert left.replay_facts() == (True, (("openai_response", "endpoint", "model"),))
        assert root._snapshot_unchanged(left)
    new_tail = portable[-1].append(msg(MessageRole.USER, "after cut", "r"))
    root.store.replace(new_tail)
    assert root._snapshot_unchanged(left)
    root.reset()
    assert left.turns == portable
    assert left.replay_messages() == (portable[-1].messages[-1],)


def test_sparse_borrow_reuses_only_selected_alias(mixed_root, monkeypatch):
    from pal.memory import native_turn_storage
    from pal.memory.turn_ir import left_span_stamp

    root = mixed_root
    def plain():
        return L1TurnIR("plain", (msg(MessageRole.USER, "x" * 4096, "u"),), L1TurnState.SETTLED)
    root.store.append(plain())
    alias = L1TurnIR("held-借", (msg(MessageRole.ASSISTANT, "held", "a"),), L1TurnState.SETTLED)
    root.store.append(alias)
    root.promote()
    with monkeypatch.context() as patch:
        patch.setattr(native_turn_storage, "_decode", lambda *_: pytest.fail("unrelated turn decoded"))
        source = root.begin_compact("held", reason="test")
        assert source.stamp == left_span_stamp((plain(), alias)) + f"@{root.cut.revision}:{root.cut.cut_id}"
        assert source.message_ids() == ("u", "a")
    root.reset()
    assert source.turns[1] is alias


def test_sparse_failure_is_retryable_without_opening_lane(mixed_root, monkeypatch):
    from pal.memory import native_turn_storage
    from pal.memory.native_turn_storage import TableCode

    root = mixed_root
    root.store.append(L1TurnIR("one", (msg(MessageRole.USER, "float", "u", metadata={"d": 2.5}),), L1TurnState.SETTLED))
    root.promote()
    table = root.store._records
    with monkeypatch.context() as patch:
        patch.setattr(native_turn_storage, "left_message_digest", lambda *_: "wrong")
        with pytest.raises(native_turn_storage.NativeTurnTableError) as error:
            root.begin_compact("same", reason="test")
        assert error.value.code is TableCode.INVALID
        assert root.active_run is None
    source = root.begin_compact("same", reason="test")
    assert table.validate_frozen_span(source.native_span)
    assert not table.validate_frozen_span(replace(source.native_span, stamp="forged"))


def test_detached_stamp_draft_rejects_wrong_count_and_foreign_owner(mixed_root, native_module):
    from concurrent.futures import ThreadPoolExecutor
    import json
    from pal.llm.serde import message_from_payload
    from pal.memory.native_turn_storage import TableCode
    from pal.memory.turn_ir import left_message_digest, left_span_stamp

    root = mixed_root
    def record():
        return L1TurnIR("t", (msg(MessageRole.USER, "x", "u", metadata={"f": 1.25}),), L1TurnState.SETTLED)
    root.store.append(record())
    table = root.store._records._native
    receipt, draft, spellings, window, bindings = table.capture_mixed_source(1, 0, "@suffix", ())
    assert receipt[0] == TableCode.OK and receipt[4] is None
    assert not window and bindings == ()
    digests = tuple(left_message_digest(message_from_payload(json.loads(w))) for w in spellings)
    assert native_module.complete_frozen_source(draft, ())[0] == TableCode.INVALID
    with ThreadPoolExecutor(max_workers=1) as executor:
        assert executor.submit(native_module.complete_frozen_source, draft, digests).result()[0] == TableCode.WRONG_OWNER
    root.reset()
    code, _, stamp, _, sealed = native_module.complete_frozen_source(draft, digests)
    assert code == TableCode.OK and stamp == left_span_stamp((record(),)) + "@suffix"
    assert table.validate_frozen_span(sealed, 1, 0, stamp)[2] is False


@pytest.mark.parametrize("native", [False, True])
def test_warm_continuity_id_mapping_uses_owner_cut_membership(native, native_module, monkeypatch):
    from pal.llm.history_projection import HistoryProjection
    from pal.memory.service import InMemoryL1Store, MemoryService
    memory = (MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=native_turn_table_factory(native_module))),
                            history_owner_factory=native_history_owner_factory(native_module)) if native else MemoryService())
    root = memory.history_root
    seed = msg(MessageRole.ASSISTANT, "summary", "seed", semantic_kind="runtime_context_summary")
    ordinary = msg(MessageRole.USER, "old conversation", "ordinary")
    root.store.append(L1TurnIR("summary-turn", (seed,), L1TurnState.SETTLED))
    root.store.append(L1TurnIR("ordinary-turn", (ordinary,), L1TurnState.SETTLED))
    projection = HistoryProjection(None, [], lambda m, **_: m, lambda _: {})
    ids = ("seed", "ordinary")
    def forbidden(*_):
        pytest.fail("warm continuity identity check read the history body")
    with monkeypatch.context() as patch:
        patch.setattr(root, "left_turns", forbidden)
        patch.setattr(root.store, "get", forbidden)
        assert projection.left_model_ids(memory, ids) == ids
    root.promote()
    with monkeypatch.context() as patch:
        patch.setattr(root, "left_turns", forbidden)
        patch.setattr(root.store, "get", forbidden)
        assert projection.left_model_ids(memory, ids) == ("continuity:seed", "ordinary")
        assert projection.left_model_ids(memory, ("ordinary",)) == ("ordinary",)


def test_native_diagnostic_right_is_exact_detached_physical_suffix(native_root, native_module, monkeypatch):
    from pal.llm.ir import MessageState
    from pal.llm.serde import message_to_payload
    if not getattr(native_module, "HISTORY_DIAGNOSTIC_RIGHT_ENABLED", False):
        pytest.skip("native diagnostic R snapshot required")
    root = native_root()
    root.store.append(L1TurnIR("left", (msg(MessageRole.USER, "old", "old"),), L1TurnState.SETTLED))
    u, a, r = (msg(MessageRole.USER, "covered", "u"), msg(MessageRole.ASSISTANT, "answer", "a"),
               msg(MessageRole.USER, "current", "r"))
    root.store.append(L1TurnIR("active", (u, a, r)))
    root.promote(include_active=True)
    assert root.cut.turn_count == 1 and root.cut.intra_messages == 2
    draft = msg(MessageRole.ASSISTANT, "original draft", "draft", state=MessageState.IN_PROGRESS)
    root.stream_right_assistant("active", draft)
    expected = [message_to_payload(m) for m in root.right_messages()]
    assert [m["message_id"] for m in expected] == ["r", "draft"]
    def forbid(*_):
        pytest.fail("diagnostic snapshot materialized history during capture")
    with monkeypatch.context() as patch:
        patch.setattr(root, "right_messages", forbid)
        patch.setattr(root.store, "get", forbid)
        captured = root.capture_diagnostic_right()
        assert captured is not None
    root.stream_right_assistant("active", replace(draft, parts=(TextPartIR("changed draft"),)))
    root.store.clear()
    assert captured.read() == expected
    empty = root.store.capture_diagnostic_right(0, 0)
    assert empty is not None and empty.read() == []
    with pytest.raises((TypeError, ValueError, RuntimeError)):
        native_module.read_diagnostic_right(object())


def test_compact_rebase_does_not_make_a_compatibility_owner_or_read_unused_history(native_module, monkeypatch):
    from pal.memory.service import MemoryService, InMemoryL1Store
    from tests.test_v3_n3_vertical_trace import _runtime, _executor, CapturingTransport

    memory = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=native_turn_table_factory(native_module))),
                           history_owner_factory=native_history_owner_factory(native_module))
    root = memory.history_root
    root.store.append(L1TurnIR("L", (msg(MessageRole.USER, "input", "u"), msg(MessageRole.ASSISTANT, "answer", "a")),
        state=L1TurnState.SETTLED))
    root.promote()
    root.begin_right_turn("R", user_message=msg(MessageRole.USER, "x" * 100_000, "r"))
    runtime = _runtime(CapturingTransport(["answer"]))
    projection = _executor(memory, runtime).projection
    try:
        def forbidden(*_):
            pytest.fail("projection rebase read history without a corresponding compatibility owner")
        with monkeypatch.context() as patch:
            patch.setattr(root, "left_messages", forbidden)
            patch.setattr(root, "left_turns", forbidden)
            patch.setattr(root, "right_messages", forbidden)
            projection.rebase(runtime, "pal:resident", root, memory_service=memory)
        assert not runtime._projection_sessions
        assert not projection.diagnostics

        # An explicitly hosted portable lineage still receives the correct
        # seed, but the raw left and empty frozen-right views are not read.
        session = runtime.endpoint_projection_session("pal:resident")
        assert session is not None and not session.frozen_message_ids()
        with monkeypatch.context() as patch:
            patch.setattr(root, "left_messages", forbidden)
            patch.setattr(root, "right_messages", forbidden)
            projection.rebase(runtime, "pal:resident", root, memory_service=memory)
        assert not projection.diagnostics
        assert session.history_left_revision == root.left_generation
        assert {"u", "a"}.issubset(session.covered_message_ids())
        assert "r" not in session.covered_message_ids()
    finally:
        runtime.close()
