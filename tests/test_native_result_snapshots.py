"""Native snapshot authority differential and physical-effect refusal tests."""
from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
from dataclasses import replace
from pathlib import Path
from random import Random

import pytest

from pal.execution.native_result_snapshots import (
    NativeSnapshotError, SnapshotCode, SnapshotOp, native_snapshot_factory,
)
from pal.execution.result_snapshots import ResultSnapshotStore
from pal.foundation.native_lifecycle_gate import native_lifecycle_gate
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def stores(native_module, tmp_path):
    if not getattr(native_module, "EXECUTION_SNAPSHOT_ENABLED", False):
        pytest.skip("snapshot-enabled native extension not built")
    gate = native_lifecycle_gate(native_module, registry=True, workers=True)
    try:
        yield ResultSnapshotStore(tmp_path / "python"), native_snapshot_factory(native_module, gate)(tmp_path / "native")
    finally:
        gate.close()


def test_differential_native_snapshot_lifetime(stores):
    portable, native = stores
    rng = Random(10235)
    pairs = {}
    owners = {f"owner{i}": set() for i in range(8)}
    pending = set()
    for step in range(420):
        action = rng.randrange(7)
        available = set(pairs)
        if action <= 1 or not available:
            key = str(step)
            pairs[key] = tuple(store.capture(f"中文-{step}", call_id=key, lifetime="round") for store in stores)
            pending.add(key)
        elif action == 2:
            name = rng.choice(list(owners))
            ids = rng.sample(sorted(available), min(len(available), rng.randrange(4)))
            for i, store in enumerate(stores):
                store.own(name, (pairs[key][i] for key in ids))
            owners[name] = set(ids)
        elif action == 3:
            name = rng.choice(list(owners))
            for store in stores:
                store.release(name)
            owners[name].clear()
        elif action == 4:
            key = rng.choice(sorted(available))
            for store in stores:
                store.finish_delivery(lifetime="round", call_id=key)
            pending.discard(key)
        elif action == 5:
            for store in stores:
                store.discard_pending()
            pending.clear()
        else:
            for store in stores:
                store.reap()
        # Own replaces an owner without an implicit reap, so compare actual
        # inventory and bytes (not a guessed eager-retirement policy).
        observed = []
        for i, store in enumerate(stores):
            values = store.references()
            observed.append(tuple((r.origin_call_id, r.digest, r.size_bytes, Path(r.path).read_bytes()) for r in values))
        assert observed[0] == observed[1], step
        remaining = {entry[0] for entry in observed[0]}
        pairs = {key: value for key, value in pairs.items() if key in remaining}


def test_failed_unlink_retry_does_not_remove_other_file(stores, tmp_path):
    _, store = stores
    ref = store.capture("copy", call_id="c", lifetime="s")
    path = Path(ref.path)
    outside = tmp_path / "outside"
    outside.write_text("unrelated")
    path.unlink()
    path.symlink_to(outside)
    store.finish_delivery(lifetime="s", call_id="c")
    # The native effect explicitly refuses a substituted symlink. Its
    # retirement ticket settles Retry, and the unrelated target is intact.
    assert store.references() == (ref,)
    assert path.is_symlink() and outside.read_text() == "unrelated"
    path.unlink()
    path.write_text("copy")
    store.reap()
    assert not path.exists()
    with pytest.raises(NativeSnapshotError) as exc:
        store.own("reader", (ref,))
    assert exc.value.code == SnapshotCode.STALE


def test_native_reap_never_calls_python_unlink(stores, monkeypatch):
    _, store = stores
    ref = store.capture("copy", call_id="c", lifetime="s")
    def forbidden(*args, **kwargs):
        raise AssertionError("native reaper used Python unlink")
    with monkeypatch.context() as patch:
        patch.setattr(Path, "unlink", forbidden)
        store.finish_delivery(lifetime="s", call_id="c")
    assert not Path(ref.path).exists()
    assert not store.references()


def test_parallel_readers_and_owners_share_no_python_authority(stores):
    _, store = stores
    ref = store.capture("stable", call_id="c", lifetime="s")
    with ThreadPoolExecutor(max_workers=12) as pool:
        owners = tuple(pool.map(lambda _: store.new_owner(), range(96)))
        list(pool.map(lambda owner: store.own(owner, (ref,)), owners))
        store.finish_delivery(lifetime="s", call_id="c")
        assert all(pool.map(lambda _: store.lookup_path(ref.path) == ref, range(96)))
        list(pool.map(store.release, owners[:-1]))
        assert Path(ref.path).exists()
        store.release(owners[-1])
    assert not Path(ref.path).exists()
    assert not store.references()


def test_ref_identity_conflict_is_atomic_and_history_transfer_conservative(stores):
    _, store = stores
    ref = store.capture("keep", call_id="c", lifetime="s")
    different = replace(ref, digest="other")
    with pytest.raises(NativeSnapshotError) as exc:
        store.own("reader", (different,))
    assert exc.value.code == SnapshotCode.CONFLICT
    assert store.references() == (ref,)
    unknown = replace(ref, snapshot_id="a"*32, path=str(store.root / ("a"*32+".txt")))
    with pytest.raises(NativeSnapshotError):
        store._write(SnapshotOp.TRANSFER, ((((1, "history", "turn"), ((unknown.snapshot_id, unknown.path, unknown.digest, unknown.size_bytes, unknown.origin_call_id, unknown.coverage),)),), ()))
    assert store._call(SnapshotOp.IS_CONSERVATIVE)
    store.finish_delivery(lifetime="s", call_id="c")
    assert Path(ref.path).exists()


def test_native_capture_is_streamed_without_python_file_writer(stores, monkeypatch):
    _, store = stores
    import hashlib
    expected = hashlib.sha256(b"first\0\xfflast").hexdigest()
    def forbidden(*args, **kwargs):
        raise AssertionError("native capture used Python file/digest effects")
    with monkeypatch.context() as patch:
        patch.setattr(Path, "open", forbidden)
        patch.setattr(hashlib, "sha256", forbidden)
        ref = store.capture_chunks((b"first", b"\0\xff", b"last"), call_id="bytes", lifetime="s")
    assert ref.digest == expected
    assert ref.size_bytes == len(b"first\0\xfflast")
    assert Path(ref.path).read_bytes() == b"first\0\xfflast"
    assert (Path(ref.path).stat().st_mode & 0o777) == 0o400
    assert store.references() == (ref,)


def test_native_capture_generator_failure_aborts_owned_pending_file(stores):
    _, store = stores
    def chunks():
        yield b"first"
        raise OSError("input source stopped")
    with pytest.raises(OSError, match="input source stopped"):
        store.capture_chunks(chunks(), call_id="failed", lifetime="s")
    assert not store.references()
    assert not tuple(store.root.glob("*.pending"))
    assert not tuple(store.root.glob("*.txt"))
    # The terminal abort released the persistent FF capture admission.
    assert Path(store.capture("next", call_id="next", lifetime="s").path).read_text() == "next"


def test_native_capture_separate_ledger_retirement_and_full_credits(stores):
    from pal.execution.native_result_snapshots import CaptureCode, CaptureOp, CaptureReceipt
    _, store = stores
    captures = []
    try:
        for index in range(8):
            reply = CaptureReceipt.from_value(store._binding.result_snapshot_capture_begin(
                store._number, (("s", str(index)), "full")))
            assert reply.code is CaptureCode.OK and reply.active
            captures.append(reply.number)
        overflow = CaptureReceipt.from_value(store._binding.result_snapshot_capture_begin(
            store._number, (("s", "overflow"), "full")))
        assert overflow.code is CaptureCode.FULL
        code, _ = store._binding.result_snapshot_retire(store._number)
        assert code == SnapshotCode.BUSY
        assert not store.references()
    finally:
        for number in captures:
            closed = store._capture_apply(number, CaptureOp.ABANDON)
            assert closed.code is CaptureCode.OK and not closed.active
    assert not tuple(store.root.glob("*.pending"))


def test_snapshot_restore_contract_refuses_old_native_binding():
    from types import SimpleNamespace

    old = SimpleNamespace(EXECUTION_SNAPSHOT_ENABLED=1, EXECUTION_SNAPSHOT_CAPTURE_ENABLED=1,
                          EXECUTION_SNAPSHOT_REAP_ENABLED=1, EXECUTION_SNAPSHOT_SWEEP_ENABLED=1,
                          EXECUTION_SNAPSHOT_PREVIEW_ENABLED=1)
    with pytest.raises(RuntimeError, match="snapshot contract v2"):
        native_snapshot_factory(old, None)
    old.EXECUTION_SNAPSHOT_RESTORE_CONTRACT = 1
    with pytest.raises(RuntimeError, match="snapshot contract v2"):
        native_snapshot_factory(old, None)


def test_native_checkpoint_reference_prepare_and_install_use_same_validation_owner(stores, tmp_path, monkeypatch):
    from copy import deepcopy
    from types import SimpleNamespace
    from pal.execution.runtime_state import ExecutionRuntimeStatePort
    from pal.execution.session_state import InMemoryLogicalExecutionState

    _, store = stores
    keep = store.capture("private saved text", call_id="c", lifetime="fixture")
    root = store.root.resolve()
    next_id = "b" * 32
    missing = replace(keep, snapshot_id=next_id, path=str(root / (next_id + ".txt")))
    bad = replace(missing, path=str(tmp_path / "not-a-snapshot.txt"))
    port = ExecutionRuntimeStatePort(SimpleNamespace(logical_state=InMemoryLogicalExecutionState(), result_snapshots=store))
    original = deepcopy(dict(port.snapshot_state()))

    def payload(ref):
        result = deepcopy(original)
        result["result_snapshots"]["refs"].append(ref.to_dict())
        return result

    outside = tmp_path / "unrelated-note"
    outside.write_text("untouched")
    def forbidden(*_args, **_kwargs):
        raise AssertionError("restore used the Python per-reference path validator")

    with monkeypatch.context() as patch:
        patch.setattr(store, "validate_reference", forbidden)
        # The whole detached batch is admitted by the native owner.
        with pytest.raises(ValueError, match="invalid result snapshot path"):
            port.prepare_restore_state(payload(bad))
        assert port.snapshot_state() == original
        prepared = port.prepare_restore_state(payload(missing))
        assert port.snapshot_state() == original
        # A successful read-only preparation is not an install permit.
        # Change only a disposable fixture entry between the two calls.
        Path(missing.path).symlink_to(outside)
        with pytest.raises(ValueError, match="invalid result snapshot path"):
            port.install_prepared_state(prepared)
        assert port.snapshot_state() == original
        assert outside.read_text() == "untouched"
        Path(missing.path).unlink()
        # Legacy recovery permits missing but correctly scoped immutable
        # references. No data read or file creation follows admission.
        prepared = port.prepare_restore_state(payload(missing))
        port.install_prepared_state(prepared)
        assert port.snapshot_state() == payload(missing)
        assert not Path(missing.path).exists()
    assert Path(keep.path).read_text() == "private saved text"


def test_native_checkpoint_refuses_redirected_snapshot_root(stores, tmp_path):
    _, store = stores
    keep = store.capture("private saved text", call_id="c", lifetime="fixture")
    baseline = store.snapshot_state()
    root = store.root.resolve()
    original = tmp_path / "original-root"
    unrelated = tmp_path / "other-root"
    unrelated.mkdir()
    note = unrelated / Path(keep.path).name
    note.write_text("unrelated")
    root.rename(original)
    try:
        root.symlink_to(unrelated, target_is_directory=True)
        with pytest.raises(ValueError, match="invalid result snapshot path"):
            store.validate_restore_references((keep,))
        with pytest.raises(ValueError, match="invalid result snapshot path"):
            store.restore_refs(baseline)
        assert store.snapshot_state() == baseline and note.read_text() == "unrelated"
    finally:
        root.unlink()
        original.rename(root)
    assert Path(keep.path).read_text() == "private saved text"


def test_native_restore_sweeps_orphan_names_under_exclusive_ledger_fence(stores, monkeypatch):
    _, store = stores
    keep = store.capture("keep", call_id="c", lifetime="s")
    store.own("durable", (keep,))
    store.restore_refs(store.snapshot_state())
    orphan = store.root / ("a"*32 + ".txt")
    abandoned = store.root / ("b"*32 + ".pending")
    note = store.root / "notes.txt"
    orphan.write_text("orphan")
    abandoned.write_text("abandoned")
    note.write_text("keep unrelated")
    def forbidden(*args, **kwargs):
        raise AssertionError("native sweep used Python filesystem effect")
    with monkeypatch.context() as patch:
        patch.setattr(Path, "iterdir", forbidden)
        patch.setattr(Path, "unlink", forbidden)
        store.finish_restore()
    assert not orphan.exists() and not abandoned.exists()
    assert note.read_text() == "keep unrelated"
    assert Path(keep.path).read_text() == "keep"


def test_native_stream_ranges_match_python_utf8_replacement_across_chunks(stores, tmp_path, monkeypatch):
    portable, native = stores
    rng = Random(1937)
    source = tmp_path / "stream"
    data = b"a" * (256 * 1024 - 2) + "😀".encode() + rng.randbytes(256 * 1024 + 19) + b"\xe1\x80"
    source.write_bytes(data)
    streams = [("stdout", source, 0, len(data))]
    for index in range(220):
        start = rng.randrange(len(data))
        streams.append((str(index), source, start, min(len(data), start + rng.randrange(128))))
    expected = portable.capture_streams(streams, call_id="stream", lifetime="s")
    def forbidden(*args, **kwargs):
        raise AssertionError("native stream capture used Python file reads")
    with monkeypatch.context() as patch:
        patch.setattr(Path, "open", forbidden)
        actual = native.capture_streams(streams, call_id="stream", lifetime="s")
    assert actual.digest == expected.digest
    assert actual.size_bytes == expected.size_bytes
    assert Path(actual.path).read_bytes() == Path(expected.path).read_bytes()
    assert actual.coverage == expected.coverage


def test_native_preview_matches_byte_split_unicode_and_holds_read_permission(stores, monkeypatch):
    portable, native = stores
    data = "中文😀".encode() + b"\xe1\x80x\xff" + "世界".encode()
    expected = portable.capture_chunks((data,), call_id="p", lifetime="s")
    actual = native.capture_chunks((data,), call_id="p", lifetime="s")
    for budget in range(-1, len(data)+3):
        reference = portable.preview(expected, budget)
        def forbidden(*args, **kwargs):
            raise AssertionError("native preview used Python file reads")
        with monkeypatch.context() as patch:
            patch.setattr(Path, "open", forbidden)
            assert native.preview(actual, budget) == reference
    # A retired file identity cannot gain a preview loan even if its old
    # path is supplied as a value.
    native.finish_delivery(lifetime="s", call_id="p")
    with pytest.raises(OSError, match="authority=stale"):
        native.preview(actual, 10)


def test_parallel_native_capture_preview_and_retirement_are_joined(stores):
    _, store = stores

    def worker(index):
        for iteration in range(12):
            label = f"{index}-{iteration}"
            text = (label + " 中文 😀\n") * 1024
            ref = store.capture(text, call_id=label, lifetime="parallel")
            assert store.preview(ref, 64).startswith(label)
            assert Path(ref.path).read_text() == text
            store.finish_delivery(lifetime="parallel", call_id=label)

    with ThreadPoolExecutor(max_workers=4) as pool:
        list(pool.map(worker, range(4)))
    assert not store.references()
    assert not tuple(store.root.glob("*.txt"))
    assert not tuple(store.root.glob("*.pending"))


def test_native_history_tool_publication_transfers_only_reference_facts(stores, native_module, monkeypatch):
    from pal.llm.ir import LLMMessageIR, MessageRole
    from pal.memory.native_turn_storage import NativeTurnTable, native_turn_table_factory
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.turn_ir import L1TurnStore
    from pal.shared.tool_protocol import ToolCallIR, ToolResultIR
    from pal.shared.result_snapshot import NativeHistoryReferenceFacts
    from pal.execution.native_result_snapshots import NativeResultSnapshotStore

    if not getattr(native_module, "HISTORY_TOOL_MUTATION_ENABLED", False):
        pytest.skip("native tool-result mutation required")
    for snapshots in stores:
        memory = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=native_turn_table_factory(native_module))))
        old = snapshots.capture("old content", call_id="old", lifetime="s")
        new = snapshots.capture("new content", call_id="c", lifetime="s")
        memory.begin_l1_turn("t", user_message=LLMMessageIR(MessageRole.USER,
            metadata={"result_snapshots": [old.to_dict()]}))
        snapshots.bind_history(memory.history)
        try:
            snapshots.finish_delivery(lifetime="s", call_id="old")
            call = ToolCallIR("c", "inspect")
            memory.history.stream_assistant("t", LLMMessageIR(MessageRole.ASSISTANT, (call,), message_id="assistant"))
            before = memory.active_l1_turn("t")
            invalid = replace(new, path=str(snapshots.root / "wrong.txt"))
            def forbidden(*args, **kwargs):
                raise AssertionError("snapshot ownership read full history")
            with monkeypatch.context() as patch:
                patch.setattr(NativeTurnTable, "get", forbidden)
                patch.setattr(NativeTurnTable, "prepare", forbidden)
                if isinstance(snapshots, NativeResultSnapshotStore):
                    patch.setattr(NativeHistoryReferenceFacts, "materialize", forbidden)
                    patch.setattr(snapshots, "validate_reference", forbidden)
                with pytest.raises(ValueError, match="invalid result snapshot path"):
                    memory.publish_native_l1_tool_result("t", ToolResultIR("c", "inspect", "bad", snapshot_refs=(invalid,)), rollback=True)
                path = Path(new.path)
                original = path.with_suffix(".saved")
                path.rename(original)
                try:
                    path.symlink_to(old.path)
                    with pytest.raises(ValueError, match="invalid result snapshot path"):
                        memory.publish_native_l1_tool_result("t", ToolResultIR("c", "inspect", "symlink", snapshot_refs=(new,)), rollback=True)
                finally:
                    path.unlink(missing_ok=True)
                    original.rename(path)
                publication = memory.publish_native_l1_tool_result("t", ToolResultIR("c", "inspect", "good",
                    snapshot_refs=(old, new)), rollback=True)
                assert publication is not None and publication.rollback is not None
                assert memory.has_successful_tool("inspect")
                # Finish pending to prove history takes ownership, not a coincidental pending pin.
                snapshots.finish_delivery(lifetime="s", call_id="c")
                assert {r.snapshot_id for r in snapshots.references()} == {old.snapshot_id, new.snapshot_id}
                assert Path(old.path).exists() and Path(new.path).exists()
                memory.rollback_native_l1_tool_result(publication)
                assert not memory.has_successful_tool("inspect")
            assert memory.active_l1_turn("t") == before
            assert snapshots.references() == (old,)
            assert Path(old.path).exists() and not Path(new.path).exists()
        finally:
            snapshots.unbind_history(memory.history)


def test_core_tool_delivery_failure_rolls_back_native_history_without_python_ir(stores, native_module, monkeypatch, tmp_path):
    import asyncio
    from types import SimpleNamespace
    from pal.execution.backend import build_execution_runtime
    from pal.llm.ir import LLMMessageIR, MessageRole
    from pal.memory.capabilities import register_with_core as register_memory
    from pal.memory.native_turn_storage import NativeTurnTable, native_turn_table_factory
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.turn_ir import L1TurnStore
    from pal.shared.result_snapshot import NativeHistoryReferenceFacts
    from pal.shared.tool_protocol import ToolCallIR, ToolExecutionResult
    from tests.core_factory import build_core, build_context

    if not getattr(native_module, "HISTORY_TOOL_MUTATION_ENABLED", False):
        pytest.skip("native tool-result mutation required")
    _, snapshots = stores
    runtime = build_execution_runtime(result_snapshots=snapshots)
    core = build_core(context=build_context(execution_runtime=runtime))
    memory = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=native_turn_table_factory(native_module))))
    register_memory(core.context, memory)
    try:
        context = runtime.begin_tool_result_turn(turn_id="t", scope_key="scope", input_id="input")
        memory.begin_l1_turn("t", user_text="fixed")
        call = ToolCallIR("c", "inspect")
        memory.history.stream_assistant("t", LLMMessageIR(MessageRole.ASSISTANT, (call,), message_id="assistant"))
        before = memory.active_l1_turn("t")
        runtime.bind_result_history(memory)
        ref = snapshots.capture("owned output", call_id="c", lifetime=context.execution_lifetime_id)
        result = ToolExecutionResult("inspect", True, "preview", call_id="c",
                                     context_delivery={"mock_delivery": True}, snapshot_refs=(ref,))
        def forbidden(*args, **kwargs):
            raise AssertionError("native tool effect used compatibility history or materialized native refs")
        def fail_commit(**_kwargs):
            # The new result has been published and the native snapshot owner
            # protects its file before the dependent delivery transaction.
            assert memory.has_successful_tool("inspect") and Path(ref.path).exists()
            raise RuntimeError("dependent delivery refused")
        with monkeypatch.context() as patch:
            patch.setattr(NativeTurnTable, "get", forbidden)
            patch.setattr(NativeTurnTable, "prepare", forbidden)
            patch.setattr(NativeHistoryReferenceFacts, "materialize", forbidden)
            patch.setattr(memory, "append_l1_tool_result", forbidden)
            patch.setattr(memory, "rollback_l1_tool_result", forbidden)
            patch.setattr(runtime, "commit_tool_delivery", fail_commit)
            with pytest.raises(RuntimeError, match="dependent delivery refused"):
                asyncio.run(core.turn_executor._append_l1_tool_result_async(SimpleNamespace(turn_id="t"), call, result))
        assert memory.active_l1_turn("t") == before
        assert not memory.has_successful_tool("inspect")
        assert not snapshots.references() and not Path(ref.path).exists()

        ref = snapshots.capture("next output", call_id="c", lifetime=context.execution_lifetime_id)
        result = ToolExecutionResult("inspect", True, "committed", call_id="c", snapshot_refs=(ref,))
        with monkeypatch.context() as patch:
            patch.setattr(NativeTurnTable, "get", forbidden)
            patch.setattr(NativeTurnTable, "prepare", forbidden)
            patch.setattr(NativeHistoryReferenceFacts, "materialize", forbidden)
            patch.setattr(memory, "append_l1_tool_result", forbidden)
            asyncio.run(core.turn_executor._append_l1_tool_result_async(SimpleNamespace(turn_id="t"), call, result))
        assert not memory.active_l1_turn("t").pending_call_ids
        assert snapshots.references() == (ref,) and Path(ref.path).exists()
    finally:
        core.close()


def test_native_reference_pin_legacy_metadata_uses_explicit_cold_reader(stores, native_module, monkeypatch):
    from pal.llm.ir import LLMMessageIR, MessageRole
    from pal.memory.native_turn_storage import native_turn_table_factory
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.turn_ir import L1TurnStore
    from pal.shared.result_snapshot import NativeHistoryReferenceFacts
    from pal.shared.tool_protocol import ToolCallIR, ToolResultIR

    if not getattr(native_module, "HISTORY_TOOL_MUTATION_ENABLED", False):
        pytest.skip("native tool-result mutation required")
    _, snapshots = stores
    memory = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=native_turn_table_factory(native_module))))
    ref = snapshots.capture("legacy", call_id="old", lifetime="s")
    legacy = {**ref.to_dict(), "size_bytes": str(ref.size_bytes), "old_extra_field": 1}
    memory.begin_l1_turn("t", user_message=LLMMessageIR(MessageRole.USER, metadata={"result_snapshots": [legacy]}))
    snapshots.bind_history(memory.history)
    try:
        snapshots.finish_delivery(lifetime="s", call_id="old")
        memory.history.stream_assistant("t", LLMMessageIR(MessageRole.ASSISTANT, (ToolCallIR("c", "probe"),), message_id="a"))
        observed = []
        original = NativeHistoryReferenceFacts.materialize
        def read(facts):
            observed.append(facts.canonical)
            return original(facts)
        monkeypatch.setattr(NativeHistoryReferenceFacts, "materialize", read)
        publication = memory.publish_native_l1_tool_result("t", ToolResultIR("c", "probe", "done"), rollback=True)
        assert publication is not None and snapshots.references() == (ref,)
        memory.rollback_native_l1_tool_result(publication)
        assert observed and not any(observed)
        assert snapshots.references() == (ref,) and Path(ref.path).exists()
    finally:
        snapshots.unbind_history(memory.history)


def test_native_user_context_reference_pin_handoff_and_idempotence(stores, native_module, monkeypatch):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.native_turn_storage import NativeTurnTable, native_turn_table_factory
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.turn_ir import L1TurnStore
    from pal.shared.result_snapshot import NativeHistoryReferenceFacts

    if not getattr(native_module, "HISTORY_CONTEXT_MUTATION_ENABLED", False):
        pytest.skip("native context mutation required")
    _, snapshots = stores
    memory = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=native_turn_table_factory(native_module))))
    memory.begin_l1_turn("context", user_text="task")
    snapshots.bind_history(memory.history)
    ref = snapshots.capture("context evidence", call_id="ctx", lifetime="s")
    message = LLMMessageIR(MessageRole.USER, (TextPartIR("tool supplied context"),), message_id="ctx",
                           metadata={"result_snapshots": [ref.to_dict()]})
    try:
        def forbidden(*args, **kwargs):
            raise AssertionError("native context reference handoff materialized a record or pin")
        with monkeypatch.context() as patch:
            patch.setattr(NativeTurnTable, "get", forbidden)
            patch.setattr(NativeTurnTable, "prepare", forbidden)
            patch.setattr(NativeHistoryReferenceFacts, "materialize", forbidden)
            assert memory.publish_native_l1_user_contexts("context", (message,))
            record = memory.active_l1_record("context")
            assert memory.publish_native_l1_user_contexts("context", (message,))
            assert memory.active_l1_record("context") is record
            snapshots.finish_delivery(lifetime="s", call_id="ctx")
            assert snapshots.references() == (ref,) and Path(ref.path).exists()
        assert memory.active_l1_turn("context").messages[-1] == message
    finally:
        snapshots.unbind_history(memory.history)
    assert not snapshots.references() and not Path(ref.path).exists()


@pytest.mark.parametrize("backend", ["python", "native"])
def test_initial_ref_batch_keeps_only_live_refs_and_reads_only_legacy(stores, native_module, monkeypatch, backend):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.native_turn_storage import native_turn_table_factory
    from pal.memory.turn_ir import L1TurnIR, L1TurnState, L1TurnStore

    if not getattr(native_module, "HISTORY_INITIAL_SNAPSHOT_REFERENCES_ENABLED", False):
        pytest.skip("native initial reference batch required")
    snapshots = stores[backend == "native"]
    store = L1TurnStore(table_factory=native_turn_table_factory(native_module))
    first, legacy, hidden, live = (snapshots.capture(name, call_id=name, lifetime="s")
                                   for name in ("first", "legacy", "hidden", "live"))

    def message(role, ident, data):
        return LLMMessageIR(role, (TextPartIR(ident),), message_id=ident, metadata={"result_snapshots": data})

    store.append(L1TurnIR("empty", ()))
    store.append(L1TurnIR("first", (message(MessageRole.USER, "u", [first.to_dict()]),), L1TurnState.SETTLED))
    store.append(L1TurnIR("legacy", (message(MessageRole.USER, "u", [{**legacy.to_dict(),
        "size_bytes": str(legacy.size_bytes)}]),), L1TurnState.SETTLED))
    store.append(L1TurnIR("active", (message(MessageRole.ASSISTANT, "a", [hidden.to_dict()]),)))
    store.stream_assistant("active", message(MessageRole.ASSISTANT, "a", [live.to_dict()]))
    reads = []
    read = store._records.get

    def read_legacy(identity):
        reads.append(identity)
        assert identity == "legacy"
        return read(identity)

    with monkeypatch.context() as patch:
        patch.setattr(store._records, "get", read_legacy)
        snapshots.bind_history(store)
        snapshots.bind_history(store)
    assert reads == ["legacy"]
    for ref in (first, legacy, hidden, live):
        snapshots.finish_delivery(lifetime="s", call_id=ref.origin_call_id)
    assert not Path(hidden.path).exists()
    assert all(Path(ref.path).exists() for ref in (first, legacy, live))
    snapshots.unbind_history(store)
    assert not any(Path(ref.path).exists() for ref in (first, legacy, live))


@pytest.mark.parametrize("backend", ["python", "native"])
def test_initial_ref_batch_fences_reentrant_validation_and_can_retry(stores, native_module, monkeypatch, backend):
    from dataclasses import replace
    from pal.memory.native_turn_storage import NativeTurnTableError, TableCode, native_turn_table_factory
    from pal.memory.turn_ir import L1TurnIR, L1TurnStore
    from tests.test_result_snapshots import result_turn

    if not getattr(native_module, "HISTORY_INITIAL_SNAPSHOT_REFERENCES_ENABLED", False):
        pytest.skip("native initial reference batch required")
    snapshots = stores[backend == "native"]
    store = L1TurnStore(table_factory=native_turn_table_factory(native_module))
    ref = snapshots.capture("content", call_id="c", lifetime="s")
    store.append(result_turn(ref))
    capture = store.capture_snapshot_references

    def interleave():
        receipt = capture()
        def changed():
            store.replace_all([L1TurnIR("new", ())])
            receipt.check_current()
        return replace(receipt, check_current=changed)

    with monkeypatch.context() as patch:
        patch.setattr(store, "capture_snapshot_references", interleave)
        with pytest.raises(NativeTurnTableError) as failure:
            snapshots.bind_history(store)
        assert failure.value.code is TableCode.STALE
    assert id(store) not in snapshots._histories and not store._change_listeners
    snapshots.bind_history(store)
    snapshots.finish_delivery(lifetime="s", call_id="c")
    assert not Path(ref.path).exists()
    snapshots.unbind_history(store)
