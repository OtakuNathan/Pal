"""Actual native/portable resident v2 disk parity, not a mocked codec."""
from __future__ import annotations

from copy import deepcopy
import os
from pathlib import Path
from random import Random

import pytest

from pal.memory.persistence.checkpoint import ResidentCheckpointStore, ResidentCheckpointError
from pal.memory.persistence.journal import ResidentJournalStore, LegacyResidentJournalStore
from pal.memory.persistence.journal_fence import HEAD_NAME, journal_fence
from pal.memory.persistence.journal_wire import JournalCode, MappedJournalError, WriteExtent
from pal.memory.persistence.mapped_journal import MappedJournalStore, _read_head
from pal.memory.persistence.native_journal import NativeMappedJournalStore
from pal.foundation.encryption import _read_runtime_master_key
from tests.test_native_live_bridge import native_module  # noqa: F401


def snapshot(text: str = "secret plaintext marker") -> dict:
    return {"schema_version": "1", "logical_coroutine_id": "pal:resident",
            "workflow_id": "pal:resident", "stage_key": "round", "sequence": 1,
            "producer_fencing_token": 1, "runtime_spec_hash": "test-spec",
            "modules": {"memory": {"schema_version": "1", "payload": {
                "l1_turns": [{"turn_id": "t0", "messages": [{"message_id": "m0", "text": text}]}],
                "cursor": {"count": 0}}}, "execution": {"payload": {"items": []}}}}


def disk_head(root: Path):
    key = _read_runtime_master_key(root / "data/security/runtime_state.key")
    with journal_fence(root, write=False) as directory:
        return _read_head(directory, key)


@pytest.fixture(params=["python", "native"])
def backend(request, tmp_path):
    if request.param == "python":
        return MappedJournalStore(tmp_path)
    module = request.getfixturevalue("native_module")
    if not getattr(module, "PERSISTENCE_V2_ENABLED", False):
        pytest.skip("native journal extension required")
    return NativeMappedJournalStore(tmp_path, module)


def test_mapped_committed_extent_stale_writer_and_rebase(backend, tmp_path):
    value = snapshot("secret marker" * 30000)
    assert backend.read() is None
    assert backend.save(value)
    first_bytes = backend.last_bytes
    stale = ResidentJournalStore(tmp_path)
    assert stale.read() == value
    value["stage_key"] = "next"
    assert backend.save(value)
    assert backend.sequence == 2 and backend.last_bytes < first_bytes // 100
    value["sequence"] = 2
    with pytest.raises(MappedJournalError, match="stale"):
        stale.save(value)
    assert stale.read() == value
    assert not backend.save(value)
    old = disk_head(tmp_path)
    log = tmp_path / "data/core" / old.log_name
    assert b"secret marker" not in log.read_bytes()
    with log.open("ab") as output:
        output.write(b"uncommitted non-record tail")
    assert backend.read() == value
    value["stage_key"] = "third"
    assert backend.save(value)
    value["sequence"] = 3
    assert log.stat().st_size == disk_head(tmp_path).extent
    assert ResidentJournalStore(tmp_path).read() == value
    assert backend.save(value, rebase=True)
    assert backend.sequence == 4
    assert not log.exists()


def test_mapped_corruption_blocks_ordinary_rebase_until_explicit_reset(backend, tmp_path):
    value = snapshot()
    assert backend.save(value)
    old = disk_head(tmp_path)
    log = tmp_path / "data/core" / old.log_name
    damaged = bytearray(log.read_bytes())
    damaged[105] ^= 1
    log.write_bytes(damaged)
    head_path = tmp_path / "data/core" / HEAD_NAME
    original_head = head_path.read_bytes()
    with pytest.raises(ResidentCheckpointError):
        backend.read()
    with pytest.raises(ResidentCheckpointError):
        backend.save(value, rebase=True)
    assert head_path.read_bytes() == original_head
    assert log.read_bytes() == damaged
    empty = snapshot("")
    assert backend.reset(empty)
    assert backend.sequence == 2
    empty["sequence"] = 2
    assert ResidentJournalStore(tmp_path).read() == empty
    assert log.exists() and log.read_bytes() == damaged


def test_native_portable_cross_write_random_order_and_deltas(native_module, tmp_path):
    if not getattr(native_module, "PERSISTENCE_V2_ENABLED", False):
        pytest.skip("native journal extension required")
    native = NativeMappedJournalStore(tmp_path, native_module)
    portable = MappedJournalStore(tmp_path)
    value = snapshot()
    assert native.save(value)
    rng = Random(11029)
    for index in range(1, 100):
        stores = (portable, native) if index % 2 else (native, portable)
        assert stores[0].read() == value
        turns = value["modules"]["memory"]["payload"]["l1_turns"]
        choice = rng.randrange(5)
        if choice == 0:
            turns.append({"turn_id": f"t{index}", "messages": [{"message_id": f"m{index}", "text": "中文😀" * 32}]})
        elif choice == 1 and turns:
            turns[rng.randrange(len(turns))]["messages"].append({"message_id": f"m{index}", "text": str(index)})
        elif choice == 2 and len(turns) > 1:
            del turns[rng.randrange(len(turns))]
        elif choice == 3:
            turns.reverse()
        else:
            value["modules"]["execution"]["payload"]["items"].append({"idx": index, "flag": bool(index % 2)})
        value["stage_key"] = f"stage-{index}"
        assert stores[0].save(value, rebase=(index % 17 == 0))
        value["sequence"] = index + 1
        assert stores[1].read() == value


def test_native_and_portable_preserve_history_owner_records_across_reopen(native_module, tmp_path):
    if not getattr(native_module, "PERSISTENCE_V2_ENABLED", False):
        pytest.skip("native journal extension required")
    value = snapshot("Unicode history 中文🙂")
    message = value["modules"]["memory"]["payload"]["l1_turns"][0]["messages"][0]
    message["metadata"] = {
        "conversation_origin": "local synthetic fixture",
        "continuity_part_index": 0,
        "provider_diagnostics": {"detail": "opaque diagnostic"},
        "pal_effort_update": {"endpoint_id": "fixture", "model_id": "model"},
    }
    assert MappedJournalStore(tmp_path).save(value)
    assert NativeMappedJournalStore(tmp_path, native_module).read() == value

    # Change only owner data, retaining the exact message body and legacy
    # noncanonical marker. Reopen from disk for every read and write.
    message["metadata"]["provider_diagnostics"]["detail"] = "changed diagnostic"
    for writer, reader in (
        (lambda: NativeMappedJournalStore(tmp_path, native_module), lambda: MappedJournalStore(tmp_path)),
        (lambda: MappedJournalStore(tmp_path), lambda: NativeMappedJournalStore(tmp_path, native_module)),
    ):
        store = writer()
        assert store.read() is not None
        value["stage_key"] += "-next"
        assert store.save(value)
        value["sequence"] += 1
        assert reader().read() == value
        assert reader().read() == value
    assert "Unicode history 中文🙂" == message["text"]


def test_native_writer_refuses_read_fence_and_legacy_bypass(native_module, tmp_path):
    if not getattr(native_module, "PERSISTENCE_V2_ENABLED", False):
        pytest.skip("native journal extension required")
    native = NativeMappedJournalStore(tmp_path, native_module)
    legacy = LegacyResidentJournalStore(tmp_path)
    value = snapshot()
    assert native.save(value)
    with journal_fence(tmp_path, write=False):
        with pytest.raises(MappedJournalError) as exc:
            native.save(value, rebase=True)
        assert exc.value.code is JournalCode.BUSY
    with pytest.raises(ResidentCheckpointError, match="legacy write refused"):
        legacy.save(value)
    with pytest.raises(ResidentCheckpointError, match="legacy publish refused"):
        ResidentCheckpointStore(tmp_path).publish(value)
    assert native.read() == value


def test_explicit_legacy_import_and_verified_export_for_source_key(native_module, tmp_path):
    from scripts.migrate_resident_journal import import_legacy, export_legacy
    source = tmp_path / "source"
    source.mkdir()
    legacy = LegacyResidentJournalStore(source)
    value = snapshot()
    legacy.save(value)
    value["stage_key"] = "legacy-delta"
    legacy.save(value)
    value["sequence"] = 2
    original_base = legacy.base.path.read_bytes()
    native = NativeMappedJournalStore(source, native_module)
    with pytest.raises(MappedJournalError, match="legacy_present"):
        native.read()
    assert import_legacy(source) == 2
    assert legacy.base.path.read_bytes() == original_base
    assert native.read() == value
    destination = tmp_path / "export"
    assert export_legacy(source, destination) == 2
    assert ResidentCheckpointStore(destination, read_only=True, key_root=source).read() == value
    assert not (destination / "data/security/runtime_state.key").exists()
    assert ResidentJournalStore(source).read() == value


def test_portable_unknown_head_publication_resolves_cursor(tmp_path, monkeypatch):
    store = MappedJournalStore(tmp_path)
    value = snapshot()
    assert store.save(value)
    sync = os.fsync
    replaced = False
    replace = os.replace

    def mark_replace(*args, **kwargs):
        nonlocal replaced
        replace(*args, **kwargs)
        if args[1] == HEAD_NAME:
            replaced = True

    def fail_after_replace(fd):
        if replaced:
            raise OSError(5, "injected head directory sync failure")
        sync(fd)

    value["stage_key"] = "unknown"
    with monkeypatch.context() as patch:
        patch.setattr(os, "fsync", fail_after_replace)
        patch.setattr(os, "replace", mark_replace)
        with pytest.raises(MappedJournalError) as exc:
            store.save(value)
        assert exc.value.extent is WriteExtent.UNKNOWN
        assert store.sequence == 1
    value["stage_key"] = "after"
    assert store.save(value)
    assert store.sequence == 3
    value["sequence"] = 3
    assert ResidentJournalStore(tmp_path).read() == value


def test_mapped_read_only_empty_root_does_not_create_state(tmp_path):
    root = tmp_path / "untouched"
    store = MappedJournalStore(root, read_only=True)
    assert store.read() is None
    assert not root.exists()


def test_authenticated_head_and_committed_truncation_are_not_tail_recovery(backend, tmp_path):
    value = snapshot()
    assert backend.save(value)
    head_path = tmp_path / "data/core" / HEAD_NAME
    intact = head_path.read_bytes()
    damaged = bytearray(intact)
    damaged[47] ^= 1  # authenticated sequence
    head_path.write_bytes(damaged)
    with pytest.raises(ResidentCheckpointError):
        backend.read()
    with pytest.raises(ResidentCheckpointError):
        backend.save(value, rebase=True)
    assert head_path.read_bytes() == damaged
    head_path.write_bytes(intact)
    assert backend.read() == value  # explicit successful read clears fault
    head = disk_head(tmp_path)
    log = tmp_path / "data/core" / head.log_name
    os.truncate(log, head.extent - 1)
    with pytest.raises(ResidentCheckpointError):
        backend.read()
    assert head_path.read_bytes() == intact
    assert log.stat().st_size == head.extent - 1


def test_native_readonly_empty_and_joined_close(native_module, tmp_path):
    if not getattr(native_module, "PERSISTENCE_V2_ENABLED", False):
        pytest.skip("native journal extension required")
    root = tmp_path / "untouched"
    owner = NativeMappedJournalStore(root, native_module, read_only=True)
    assert owner.read() is None
    assert not root.exists()
    with pytest.raises(MappedJournalError, match="unavailable"):
        owner.save(snapshot())
    owner.close()
    with pytest.raises(MappedJournalError, match="unavailable"):
        owner.read()


def test_missing_v2_head_never_selects_stale_legacy_after_import(tmp_path):
    from scripts.migrate_resident_journal import import_legacy
    value = snapshot()
    legacy = LegacyResidentJournalStore(tmp_path)
    assert legacy.save(value)
    assert import_legacy(tmp_path) == 1
    head = tmp_path / "data/core" / HEAD_NAME
    head.unlink()
    recovered = ResidentJournalStore(tmp_path)
    assert isinstance(recovered, MappedJournalStore)
    with pytest.raises(ResidentCheckpointError):
        recovered.read()
    with pytest.raises(ResidentCheckpointError):
        legacy.save(value)
    assert recovered.reset(value)
    assert recovered.read() == value


@pytest.mark.parametrize("async_mode", [False, True])
def test_native_journal_sole_snapshot_validation_authority(native_module, tmp_path, monkeypatch, async_mode):
    import asyncio
    import pal.memory.persistence.journal_wire as wire

    if not getattr(native_module, "PERSISTENCE_ASYNC_ENABLED" if async_mode else "PERSISTENCE_V2_ENABLED", False):
        pytest.skip("native journal extension required")

    def forbidden(*args, **kwargs):
        pytest.fail("native journal receipt underwent a second recursive validation")

    value = snapshot("opaque Unicode 中文🙂")
    value["stage_key"] = "  nonblank \u3000"
    store = NativeMappedJournalStore(tmp_path, native_module, async_mode=async_mode)

    async def invoke(op, *args):
        method = getattr(store, op + ("_async" if async_mode else ""))
        return await method(*args) if async_mode else method(*args)

    async def run():
        assert await invoke("save", value)
        assert await invoke("read") == value
        head = disk_head(tmp_path)
        # No Python coercion or schema gate may replace the typed native
        # refusal on either write entry point. The durable head stays put.
        for patch in (
            {"schema_version": "unsupported"},
            {"unknown_field": "not in the snapshot envelope"},
            {"modules": []},
            {"sequence": -1},
            {"producer_fencing_token": 0},
            {"workflow_id": ""},
            {"stage_key": "\x1c\x1d\x1e\x1f\v\f\t\r\n "},
            {"stage_key": "\u0085\u00a0\u1680" + "".join(chr(i) for i in range(0x2000, 0x200b))
                          + "\u2028\u2029\u202f\u205f\u3000"},
            {"runtime_spec_hash": " 　"},
        ):
            bad = {**value, **patch}
            for op in ("save", "reset"):
                with pytest.raises(MappedJournalError) as error:
                    await invoke(op, bad)
                assert error.value.code is JournalCode.INVALID
                assert error.value.extent is WriteExtent.NOT_APPLIED
                assert disk_head(tmp_path) == head
        # The successful native-produced value is merely converted, with
        # constant-time receipt binding; portable reads retain full checks.
        with monkeypatch.context() as scoped:
            scoped.setattr(wire, "_plain", forbidden)
            assert await invoke("read") == value
        assert MappedJournalStore(tmp_path, read_only=True).read() == value

    try:
        asyncio.run(run())
    finally:
        store.close()


def test_native_missing_head_with_generation_evidence_is_not_empty(native_module, tmp_path):
    if not getattr(native_module, "PERSISTENCE_V2_ENABLED", False):
        pytest.skip("native journal extension required")
    from scripts.migrate_resident_journal import import_legacy
    value = snapshot()
    assert LegacyResidentJournalStore(tmp_path).save(value)
    assert import_legacy(tmp_path) == 1
    (tmp_path / "data/core" / HEAD_NAME).unlink()
    native = NativeMappedJournalStore(tmp_path, native_module)
    with pytest.raises(MappedJournalError) as exc:
        native.read()
    assert exc.value.code is JournalCode.INVALID
    assert native.reset(value)
    assert native.read() == value


def test_native_history_delta_direct_owner_portable_parity(native_module, tmp_path, monkeypatch):
    if not getattr(native_module, "HISTORY_PAYLOAD_ENABLED", False):
        pytest.skip("native L1 extension required")
    import msgpack
    from pal.memory.native_turn_storage import NativeTurnTable, native_turn_table_factory
    from pal.memory.turn_ir import L1TurnStore
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.llm.serde import message_to_payload
    from pal.shared.result_snapshot import ResultSnapshotRef
    from pal.shared.tool_protocol import ToolResultIR, new_tool_call

    store = NativeMappedJournalStore(tmp_path, native_module, history_delta=True)
    history = L1TurnStore(table_factory=native_turn_table_factory(native_module))
    reference = ResultSnapshotRef("ref", "/immutable", "digest", 123)
    tool_reference = ResultSnapshotRef("tool-ref", "/tool-immutable", "digest2", 321)
    for n in range(32):
        user = LLMMessageIR(MessageRole.USER, (TextPartIR("冻结内容" * 1000),),
                            message_id=f"stable-{n}", metadata={"result_snapshots": [reference.to_dict()]} if n == 0 else {})
        turn = history.begin(f"t{n}", user_message=user)
        if n == 0:
            turn = turn.append(LLMMessageIR(MessageRole.ASSISTANT, (new_tool_call("call", "read", {}),), message_id="call-message"))
            turn = turn.append_tool_result(ToolResultIR("call", "read", "result", snapshot_refs=(tool_reference,)))
        history.replace(turn.settle())
    history.begin("active", user_text="changing prefix")
    message = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("draft"),), message_id="stream")
    history.stream_assistant("active", message)

    shell = snapshot()
    shell["modules"]["memory"]["payload"]["l1_turns"] = []

    def expected():
        value = deepcopy(shell)
        value["sequence"] = store.sequence
        value["modules"]["memory"]["payload"]["l1_turns"] = [
            {"turn_id": turn.turn_id, "state": turn.state.value, "revision": turn.revision,
             "metadata": dict(turn.metadata), "messages": [message_to_payload(m) for m in turn.messages]}
            for turn in history.turns
        ]
        return value

    def save(changed_count, *, rebase=False, changed=True):
        # Native export never requests any Python compatibility record.
        with monkeypatch.context() as patches:
            def forbidden(*args):
                raise AssertionError("checkpoint read the compatibility turn")
            patches.setattr(NativeTurnTable, "get", forbidden)
            capture = history.checkpoint_native(store.history_cursor)
        assert len(msgpack.unpackb(capture.read_payload(), raw=False)["changed"]) == changed_count
        assert store.save_history(shell, capture, rebase=rebase) is changed
        assert MappedJournalStore(tmp_path, read_only=True).read() == expected()
        return capture

    initial = save(33)
    assert initial.references == (reference, tool_reference)
    large = store.last_bytes
    # Stage-only persistence doesn't visit or encode any stable turn.
    shell["stage_key"] = "new-stage"
    save(0)
    assert store.last_bytes < large // 100
    save(0, changed=False)
    history.stream_assistant("active", LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("next"),), message_id="stream"))
    shell["stage_key"] = "draft"
    current = save(1)
    assert current.references == (reference, tool_reference)
    assert store.last_bytes < large // 100
    # Identical payload with a new revision token must still acknowledge it.
    same = history.get("active")
    history.restore_turn(same, expected=same)
    save(1, changed=False)
    save(0, changed=False)
    # Full rebase may reconstruct the frozen values, but the capture is still incremental.
    save(0, rebase=True)
    removed = tuple(turn for turn in history.turns if turn.turn_id not in {"t0", "t1"})
    history.replace_all(reversed(removed))
    assert save(len(removed)).references == ()
    # The internal lookup order may have changed after reversal. An identical
    # full portable checkpoint must invalidate the cursor without rewriting.
    previous_sequence = store.sequence
    assert store.save(expected()) is False
    assert store.sequence == previous_sequence
    assert store.history_cursor == (0, ())
    save(len(removed), changed=False)
    # Payload order still belongs to the model. Reordering real keys must
    # persist, even for a user object named like an internal lookup.
    new = expected()
    item = new["modules"]["memory"]["payload"]["l1_turns"][0]["metadata"]
    item["turn_records"] = {"b": 2, "a": 1}
    assert store.save(new)
    item["turn_records"] = {"a": 1, "b": 2}
    assert store.save(new)
    assert not store.save(new)
    restored = MappedJournalStore(tmp_path, read_only=True).read()
    record = restored["modules"]["memory"]["payload"]["l1_turns"][0]
    assert list(record["metadata"]["turn_records"]) == ["a", "b"]


def test_native_history_delta_rejects_stale_or_incomplete_capture(native_module, tmp_path):
    if not getattr(native_module, "HISTORY_PAYLOAD_ENABLED", False):
        pytest.skip("native L1 extension required")
    import msgpack
    from dataclasses import replace
    from pal.memory.native_turn_storage import native_turn_table_factory
    from pal.memory.turn_ir import L1TurnStore

    store = NativeMappedJournalStore(tmp_path, native_module, history_delta=True)
    history = L1TurnStore(table_factory=native_turn_table_factory(native_module))
    history.begin("t", user_text="one")
    shell = snapshot()
    shell["modules"]["memory"]["payload"]["l1_turns"] = []
    first = history.checkpoint_native(store.history_cursor)
    assert store.save_history(shell, first)
    base = store.history_cursor
    history.begin("u", user_text="two")
    delta = history.checkpoint_native(base)
    assert store.save_history(shell, delta)
    prior_disk = MappedJournalStore(tmp_path, read_only=True).read()
    with pytest.raises(MappedJournalError) as exc:
        store.save_history(shell, delta)
    assert exc.value.code is JournalCode.STALE
    assert store.history_cursor == (0, ())
    complete = history.checkpoint_native(store.history_cursor)
    broken = msgpack.unpackb(complete.read_payload(), raw=False)
    broken["changed"].pop()
    with pytest.raises(MappedJournalError) as exc:
        store.save_history(shell, replace(complete, payload=msgpack.packb(broken, use_bin_type=True)))
    assert exc.value.code is JournalCode.INVALID
    assert MappedJournalStore(tmp_path, read_only=True).read() == prior_disk
    assert not store.save_history(shell, complete)


def test_native_async_storage_exact_join_and_cancel(native_module, tmp_path, monkeypatch):
    import asyncio

    if not getattr(native_module, "PERSISTENCE_ASYNC_ENABLED", False):
        pytest.skip("native asynchronous journal extension required")

    async def run():
        store = NativeMappedJournalStore(tmp_path, native_module, async_mode=True)
        try:
            assert await store.read_async() is None
            with pytest.raises(MappedJournalError) as error:
                store.read()
            assert error.value.code is JournalCode.UNAVAILABLE

            value = snapshot("a durable value")
            loop = asyncio.get_running_loop()
            add_reader = loop.add_reader
            deferred = []
            # An actual FF submission proceeds, but the owner loop delays
            # consuming its real descriptor until cancellation is latched.
            with monkeypatch.context() as patches:
                patches.setattr(loop, "add_reader", lambda fd, callback: deferred.append((fd, callback)))
                writing = asyncio.create_task(store.save_async(value))
                await asyncio.sleep(0)
                assert len(deferred) == 1 and not writing.done()
                with pytest.raises(MappedJournalError) as concurrent:
                    await store.save_async(value)
                assert concurrent.value.code is JournalCode.BUSY
                with pytest.raises(MappedJournalError) as closing:
                    store.close()
                assert closing.value.code is JournalCode.BUSY
                writing.cancel()
                await asyncio.sleep(0)
                assert not writing.done()
                writing.cancel()
                await asyncio.sleep(0)
                assert not writing.done()
                add_reader(*deferred[0])
                with pytest.raises(asyncio.CancelledError):
                    await writing
            # Cancellation propagated only after the exact physical receipt
            # was consumed and its durable cursor reflected.
            assert store.sequence == 1
            assert await store.read_async() == value
            value["stage_key"] = "second"
            assert await store.save_async(value)
            value["sequence"] = 2
            assert MappedJournalStore(tmp_path, read_only=True).read() == value
            assert await store.reset_async(value)
            assert store.sequence == 3
        finally:
            store.close()

    asyncio.run(run())


def test_native_async_history_delta_portable_rollback(native_module, tmp_path, monkeypatch):
    import asyncio
    from pal.memory.native_turn_storage import native_turn_table_factory
    from pal.memory.turn_ir import L1TurnStore

    if not getattr(native_module, "HISTORY_CHECKPOINT_DELTA_ENABLED", False):
        pytest.skip("native history delta extension required")

    from pal.memory.persistence.contracts import NativeHistoryCapture

    def forbidden(*args, **kwargs):
        pytest.fail("native journal materialized history payload bytes in Python")

    monkeypatch.setattr(NativeHistoryCapture, "read_payload", forbidden)

    async def run():
        history = L1TurnStore(table_factory=native_turn_table_factory(native_module))
        history.begin("t", user_text="first")
        store = NativeMappedJournalStore(tmp_path, native_module, history_delta=True, async_mode=True)
        try:
            shell = snapshot()
            shell["modules"]["memory"]["payload"]["l1_turns"] = []
            assert await store.save_history_async(shell, history.checkpoint_native(store.history_cursor))
            history.begin("u", user_text="second")
            assert await store.save_history_async(shell, history.checkpoint_native(store.history_cursor))
            assert not await store.save_history_async(shell, history.checkpoint_native(store.history_cursor))
            point = MappedJournalStore(tmp_path, read_only=True).read()
            assert point["sequence"] == 2
            assert [t["turn_id"] for t in point["modules"]["memory"]["payload"]["l1_turns"]] == ["t", "u"]
        finally:
            store.close()

    asyncio.run(run())


def test_authored_semantic_kind_is_canonical_at_portable_write_boundary(backend, tmp_path):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.llm.serde import message_to_payload
    from pal.memory.contracts import L1MessageKind

    value = snapshot()
    assert backend.save(value)
    store = ResidentJournalStore(tmp_path)
    try:
        restored = store.read()
        message = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("portable successor"),),
                               semantic_kind=L1MessageKind.ASSISTANT_REPLY)
        payload = message_to_payload(message)
        assert type(payload["semantic_kind"]) is str
        restored["modules"]["memory"]["payload"]["l1_turns"][0]["messages"].append(payload)
        assert store.save(restored)
        assert store.read()["modules"]["memory"]["payload"]["l1_turns"][0]["messages"][-1] == payload
    finally:
        store.close()


@pytest.mark.parametrize("async_mode", [False, True])
def test_native_recovery_view_matches_portable_without_modifying_durable_snapshot(native_module, tmp_path, async_mode):
    import asyncio
    from pal.memory.persistence.journal_wire import interrupt_active_resident_turns

    value = snapshot("opaque history 中文")
    rows = value["modules"]["memory"]["payload"]["l1_turns"]
    rows[0].update(state="active", metadata={"nested": {"text": "opaque"}, "interrupt_reason": "old"})
    for i, metadata in enumerate((None, [], "historical", {"x": 1}), 1):
        rows.append({"turn_id": f"t{i}", "state": "active", "metadata": metadata, "messages": []})
    rows.extend([{"turn_id": "without-meta", "state": "active", "messages": []},
                 {"turn_id": "settled", "state": "settled", "metadata": {"state": "original"}, "messages": []},
                 {"turn_id": "interrupted", "state": "interrupted", "metadata": {"interrupt_reason": "old"}, "messages": []},
                 {"turn_id": "other", "state": None, "messages": []}])
    value["modules"]["custom"] = {"payload": {"l1_turns": [{"state": "active"}]}}
    expected = interrupt_active_resident_turns(value)
    store = NativeMappedJournalStore(tmp_path, native_module, async_mode=async_mode)

    async def invoke(name, *args):
        method = getattr(store, name + ("_async" if async_mode else ""))
        return await method(*args) if async_mode else method(*args)

    async def run():
        assert await invoke("read_recovery") is None
        assert await invoke("save", value)
        before = disk_head(tmp_path)
        assert await invoke("read_recovery") == expected
        assert await invoke("read_recovery") == expected
        assert await invoke("read") == value
        assert MappedJournalStore(tmp_path, read_only=True).read() == value
        assert disk_head(tmp_path) == before
        assert store.sequence == 1
        assert not await invoke("save", value)

    try:
        asyncio.run(run())
    finally:
        store.close()


@pytest.mark.parametrize("upgrade", [False, True])
def test_resident_startup_consumes_native_recovery_view(native_module, tmp_path, monkeypatch, upgrade):
    import asyncio
    from pal.core.native_resident_manifest import NativeResidentManifest
    from pal.memory.persistence.checkpoint import RESIDENT_LOGICAL_COROUTINE_ID
    from tests.test_resident_history import app, begin

    source = app(tmp_path)
    if upgrade:
        source.handle.core.context.module_registry.modules["memory"].runtime_state_port.schema_version = "5"
    memory = begin(source, "preserved unfinished user message")
    assert memory.l1_store.turns.get("t").state.value == "active"
    store = NativeMappedJournalStore(tmp_path, native_module, async_mode=True)
    source.history.store = source.history.native_async_store = store

    def forbidden(*args, **kwargs):
        pytest.fail("native resident recovery called the portable snapshot transformation")

    monkeypatch.setattr("pal.memory.persistence.owner.interrupt_active_resident_turns", forbidden)
    monkeypatch.setattr("tests.legacy_runtime_app.deepcopy", forbidden)

    async def run():
        assert await source.history.checkpoint_async("submission")
        original = await store.read_async()
        assert original["modules"]["memory"]["payload"]["l1_turns"][0]["state"] == "active"
        store.close()
        target = app(tmp_path)
        selected = NativeMappedJournalStore(tmp_path, native_module, async_mode=True)
        target.history.store = target.history.native_async_store = selected
        target._native_manifest = NativeResidentManifest(native_module, host=RESIDENT_LOGICAL_COROUTINE_ID)
        try:
            with monkeypatch.context() as restore:
                restore.setattr(target.history, "read_recovery_async", forbidden)
                restore.setattr(target, "_upgrade_compatible_snapshot", forbidden)
                restore.setattr(selected, "_restore_payload", forbidden)
                await target._restore_checkpoint_async()
            assert target.last_checkpoint_status == "restored", target.last_checkpoint_error
            turn = target.handle.memory_service.l1_store.turns.get("t")
            assert turn.state.value == "interrupted"
            assert turn.metadata["interrupt_reason"] == "resident process restart"
            assert turn.messages[0].text == "preserved unfinished user message"
            durable = await selected.read_async()
            assert durable["modules"]["memory"]["payload"]["l1_turns"][0]["state"] == "interrupted"
        finally:
            selected.close()

    try:
        asyncio.run(run())
    finally:
        store.close()


@pytest.mark.parametrize("async_mode", [False, True])
def test_typed_checkpoint_shell_admits_one_exact_snapshot(native_module, tmp_path, async_mode):
    import asyncio
    from dataclasses import replace
    from pal.memory.native_turn_storage import native_turn_table_factory
    from pal.memory.persistence.contracts import (
        NativeCheckpointShell, RuntimeSnapshotIdentity, SnapshotModuleContribution,
    )
    from pal.memory.persistence.journal_wire import unpack_complete_history
    from pal.memory.turn_ir import L1TurnStore

    history = L1TurnStore(table_factory=native_turn_table_factory(native_module))
    history.begin("record", user_text="checkpoint")
    shell = NativeCheckpointShell(
        RuntimeSnapshotIdentity("pal:resident", "pal:resident", "typed", 1, 1, "spec"),
        (SnapshotModuleContribution("memory", "6", {"l1_turns": [], "opaque": {"text": "中文\0"}}),
         SnapshotModuleContribution("custom", "1", {"numbers": [-(2**63), 2**64-1, 1.5], "nested": [None, True]})),
    )
    store = NativeMappedJournalStore(tmp_path, native_module, history_delta=True, async_mode=async_mode)
    capture = history.capture_complete_native_history()
    expected = deepcopy(shell.portable_snapshot())
    expected["modules"]["memory"]["payload"]["l1_turns"] = unpack_complete_history(capture)

    async def save(value, captured):
        if async_mode:
            return await store.save_history_async(value, captured)
        return store.save_history(value, captured)

    async def run():
        assert await save(shell, capture)
        point = MappedJournalStore(tmp_path, read_only=True).read()
        assert point == expected
        before = disk_head(tmp_path)
        for invalid in (
            replace(shell, modules=shell.modules + (shell.modules[0],)),
            replace(shell, modules=(replace(shell.modules[0], schema_version=""), shell.modules[1])),
            replace(shell, modules=(shell.modules[0], replace(shell.modules[1], payload=[]))),
            replace(shell, identity=replace(shell.identity, logical_coroutine_id="foreign")),
        ):
            with pytest.raises(MappedJournalError, match="invalid"):
                await save(invalid, history.capture_complete_native_history())
            assert store.sequence == 1 and disk_head(tmp_path) == before
            assert MappedJournalStore(tmp_path, read_only=True).read() == expected
        assert not await save(shell, history.capture_complete_native_history())

    try:
        asyncio.run(run())
    finally:
        store.close()


def test_native_recovery_refuses_foreign_envelope_before_reference_protection(native_module, tmp_path, monkeypatch):
    import asyncio
    from pal.core.native_resident_manifest import NativeResidentManifest
    from pal.memory.persistence.checkpoint import RESIDENT_LOGICAL_COROUTINE_ID
    from tests.test_resident_history import app, begin

    source = app(tmp_path)
    begin(source, "private fixture")
    writer = NativeMappedJournalStore(tmp_path, native_module, async_mode=True)
    source.history.store = source.history.native_async_store = writer

    async def run():
        assert await source.history.checkpoint_async("submission")
        snapshot = await writer.read_async()
        snapshot["modules"]["foreign"] = {"schema_version": "1", "payload": {}}
        assert await writer.save_async(snapshot, rebase=True)
        writer.close()
        before = disk_head(tmp_path)
        target = app(tmp_path)
        reader = NativeMappedJournalStore(tmp_path, native_module, async_mode=True)
        target.history.store = target.history.native_async_store = reader
        target._native_manifest = NativeResidentManifest(native_module, host=RESIDENT_LOGICAL_COROUTINE_ID)

        def forbidden(*args, **kwargs):
            pytest.fail("invalid module envelope reached reference protection")

        monkeypatch.setattr(target.history, "protect", forbidden)
        try:
            await target._restore_checkpoint_async()
            assert target.last_checkpoint_status == "restore_failed"
            assert "module set mismatch" in target.last_checkpoint_error
            assert disk_head(tmp_path) == before
        finally:
            reader.close()

    try:
        asyncio.run(run())
    finally:
        writer.close()


@pytest.mark.parametrize("upgrade", [False, True])
def test_real_native_history_startup_never_materializes_l1_module_dto(native_module, tmp_path, monkeypatch, upgrade):
    import asyncio
    from pal.core.native_resident_manifest import NativeResidentManifest
    from pal.memory.history_owner import native_history_owner_factory
    from pal.memory.metadata_state import NativeMemoryMetadataState
    from pal.memory.native_checkpoint_metadata import NativeMemoryCheckpointMetadata
    from pal.memory.native_turn_storage import NativeTurnTable, native_turn_table_factory
    from pal.memory.persistence.checkpoint import RESIDENT_LOGICAL_COROUTINE_ID
    from pal.memory.service import InMemoryL1Store
    from pal.memory.turn_ir import L1TurnStore
    from tests.test_resident_history import app, begin

    source = app(tmp_path)
    if upgrade:
        source.handle.core.context.module_registry.modules["memory"].runtime_state_port.schema_version = "5"
    source_memory = begin(source, "preserved interrupted history")
    from pal.memory.contracts import CompactionReceipt
    source_memory.context_epoch = 17
    receipt = CompactionReceipt("fixture", "installed", 16, 17, "summary", "stamp", "successor",
                                3, (), (), "ok", "time")
    source_memory.compaction_receipts["fixture"] = receipt
    writer = NativeMappedJournalStore(tmp_path, native_module, async_mode=True)
    source.history.store = source.history.native_async_store = writer

    def forbidden(*args, **kwargs):
        pytest.fail("detached native startup materialized a legacy history DTO")

    async def run():
        assert await source.history.checkpoint_async("submission")
        original = await writer.read_async()
        writer.close()
        target = app(tmp_path)
        memory = target.handle.memory_service
        memory.l1_store = InMemoryL1Store(L1TurnStore(table_factory=native_turn_table_factory(native_module)))
        memory.l2_store = None
        memory.metadata_state = NativeMemoryMetadataState(native_module)
        memory.history_owner_factory = native_history_owner_factory(native_module)
        memory._history_root = None
        port = target.handle.core.context.module_registry.modules["memory"].runtime_state_port
        port.native_checkpoint_metadata = NativeMemoryCheckpointMetadata(native_module, retire_legacy_projection=True)
        selected = NativeMappedJournalStore(tmp_path, native_module, history_delta=True, async_mode=True)
        target.history.store = target.history.native_async_store = target.history.native_history_store = selected
        target._native_manifest = NativeResidentManifest(native_module, host=RESIDENT_LOGICAL_COROUTINE_ID)
        target.history.coordinator.native_manifest = target._native_manifest
        from pal.core import native_resident_manifest
        original_unpack = native_resident_manifest._unpack_native
        original_protect = target.history._protect_references
        original_prepare = NativeTurnTable.prepare_cold_recovery
        events = []

        def protect(refs, **kwargs):
            events.append(("protect", kwargs.get("restoring", False)))
            return original_protect(refs, **kwargs)

        def prepare(owner, *args):
            assert events == [("protect", True)]
            events.append(("prepare", True))
            return original_prepare(owner, *args)

        def shell_only(payload):
            value = original_unpack(payload)
            assert set(value["modules"]["memory"]["payload"]) <= {"history_root"}
            return value

        try:
            with monkeypatch.context() as patch:
                patch.setattr(target.history, "protect", forbidden)
                patch.setattr("pal.memory.persistence.owner.snapshot_references", forbidden)
                patch.setattr("pal.memory.runtime_state._turn_from_payload", forbidden)
                patch.setattr(NativeTurnTable, "prepare_cold_records", forbidden)
                patch.setattr(port.native_checkpoint_metadata, "decode", forbidden)
                patch.setattr(port.native_checkpoint_metadata, "encode_header", forbidden)
                patch.setattr(NativeMemoryMetadataState, "with_snapshot", forbidden)
                patch.setattr(NativeMemoryMetadataState, "_replace", forbidden)
                patch.setattr(NativeTurnTable, "prepare_cold_recovery", prepare)
                patch.setattr(target.history, "_protect_references", protect)
                patch.setattr(target._native_manifest, "admit_recovery", forbidden)
                patch.setattr(native_resident_manifest, "_unpack_native", shell_only)
                await target._restore_checkpoint_async()
            assert target.last_checkpoint_status == "restored", target.last_checkpoint_error
            assert memory.context_epoch == 17 and memory.compaction_receipts["fixture"] == receipt
            assert not memory.l1_store.turns._records._views
            restored = memory.l1_store.turns.get("t")
            assert restored.state.value == "interrupted"
            assert restored.messages[0].text == "preserved interrupted history"
            durable = await selected.read_async()
            assert durable["sequence"] == original["sequence"] + 1
            assert durable["modules"]["memory"]["payload"]["l1_turns"][0]["state"] == "interrupted"
        finally:
            selected.close()

    try:
        asyncio.run(run())
    finally:
        writer.close()
