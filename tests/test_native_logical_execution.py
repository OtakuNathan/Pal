"""FF owner parity, file-result authority, one-use restore and isolated stores."""
from __future__ import annotations
import random
from copy import deepcopy
from concurrent.futures import ThreadPoolExecutor
from types import SimpleNamespace

import pytest

from pal.execution.native_logical_state import LogicalCode, NativeLogicalError, native_logical_state
from pal.execution.session_state import FileDeliveryManifest, FileDeliverySpan, InMemoryLogicalExecutionState
from pal.execution.runtime import ExecutionRuntime
from pal.execution.runtime_state import ExecutionRuntimeStatePort
from pal.foundation.native_lifecycle_gate import native_lifecycle_gate
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def owner(native_module):
    if not getattr(native_module, "EXECUTION_LOGICAL_ENABLED", False):
        pytest.skip("native logical capability required")
    gate = native_lifecycle_gate(native_module, registry=True, workers=True)
    try:
        yield gate
    finally:
        gate.close()


@pytest.fixture
def backend(owner, native_module):
    state = native_logical_state(native_module, owner)
    try:
        yield state
    finally:
        state.close()


def test_native_logical_result_authority_matches_reference(backend):
    reference = InMemoryLogicalExecutionState()
    rng = random.Random(20261201)
    backends = (reference, backend)
    ids = ("session-a", "session-b")
    files = ("/repo/a", "/repo/b")
    results = tuple(f"result-{i}" for i in range(8))
    digests = ("a", "b", "c")
    for index in range(450):
        session, file, digest, result = rng.choice(ids), rng.choice(files), rng.choice(digests), rng.choice(results)
        action = rng.randrange(8)
        if action == 0:
            args = dict(execution_lifetime_id=session, input_id=f"input-{rng.randrange(15)}", retention_user_turns=rng.randint(1, 5))
            returned = [state.begin_input(**args) for state in backends]
            assert returned[0] == returned[1]
        elif action in (1, 2, 3):
            line = rng.randint(1, 3)
            start = rng.randrange(5)
            end = rng.randint(start + 1, 8)
            span = FileDeliverySpan(0, end - start, line, line, start, end, 8)
            manifest = FileDeliveryManifest(file_key=file, digest=digest, total_lines=3, spans=(span,),
                operation=rng.choice(("read", "edit", "write")), before_digest=rng.choice(digests),
                inherited_ranges=((1, 2),) if rng.randrange(4) == 0 else (),
                parent_result_ids=(rng.choice(results),) if rng.randrange(3) == 0 else (),
                complete_file=rng.randrange(8) == 0)
            data = {**manifest.to_dict(), "result_id": result}
            returned = [state.record_delivery(execution_lifetime_id=session, delivery=data) for state in backends]
            assert returned[0] == returned[1]
        elif action == 4:
            args = dict(execution_lifetime_id=session, file_key=file, digest=digest, total_lines=3,
                        complete=bool(rng.randrange(2)), source=rng.choice(("delivery", "mutation")))
            for state in backends:
                state.set_file_snapshot(**args)
        elif action == 5:
            for state in backends:
                state.invalidate_file(execution_lifetime_id=session, file_key=file)
        elif action == 6:
            args = dict(execution_lifetime_id=session, result_ids=(result, result, rng.choice(results)))
            returned = [state.retire_results(**args) for state in backends]
            assert returned[0] == returned[1]
        else:
            assert reference.context(session) == backend.context(session)
        assert reference.snapshot_state() == backend.snapshot_state(), index
        visibility = None if rng.randrange(2) else frozenset(rng.sample(results, rng.randrange(9)))
        for selected_digest in (digest, ""):
            args = dict(execution_lifetime_id=session, file_key=file, digest=selected_digest)
            assert reference.file_snapshot(**args) == backend.file_snapshot(**args), index
            assert reference.file_grant(**args, visible_result_ids=visibility) == backend.file_grant(**args, visible_result_ids=visibility), index


def test_restore_is_detached_one_use_and_no_portable_backend_replacement(backend, tmp_path):
    runtime = ExecutionRuntime(runtime_root=tmp_path, logical_state=backend)
    try:
        runtime.begin_tool_result_turn(turn_id="turn", scope_key="session", input_id="input")
        port = ExecutionRuntimeStatePort(runtime)
        before = deepcopy(dict(port.snapshot_state()))
        prepared = port.prepare_restore_state(before)
        assert port.snapshot_state() == before
        backend.begin_input(execution_lifetime_id="session", input_id="later")
        with pytest.raises(NativeLogicalError) as stale:
            prepared.logical.install()
        assert stale.value.code is LogicalCode.STALE
        prepared = port.prepare_restore_state(before)
        port.install_prepared_state(prepared)
        assert runtime.logical_state is backend
        assert dict(port.snapshot_state()) == before
        with pytest.raises(NativeLogicalError) as again:
            prepared.logical.install()
        assert again.value.code is LogicalCode.STALE
        invalid = deepcopy(before)
        invalid["turn_contexts"]["turn"]["execution_lifetime_id"] = "missing"
        with pytest.raises(ValueError, match="owning lifetime"):
            port.prepare_restore_state(invalid)
        assert dict(port.snapshot_state()) == before
    finally:
        runtime.shutdown()


def test_isolated_store_retirement_and_concurrent_owner_commands(backend):
    child = backend.new_isolated()
    try:
        with ThreadPoolExecutor(max_workers=8) as pool:
            futures = [pool.submit(backend.begin_input, execution_lifetime_id="same",
                                   input_id=f"input-{i}") for i in range(40)]
            assert sorted(f.result().current_user_turn for f in futures) == list(range(1, 41))
        assert child.context("same").current_user_turn == 0
        child.retire_session("same")
        assert backend.context("same").current_user_turn == 40
        with pytest.raises(NativeLogicalError, match="retired"):
            child.begin_input(execution_lifetime_id="same", input_id="late")
        with pytest.raises(NativeLogicalError, match="retired"):
            child.set_file_snapshot(execution_lifetime_id="same", file_key="x", digest="d", total_lines=1, complete=True)
        assert child.snapshot_state()["sessions"]["same"]["file_results"] == {}
    finally:
        child.close()
    with pytest.raises(NativeLogicalError, match="missing"):
        child.context("same")
    assert backend.context("same").current_user_turn == 40


def test_native_logical_raw_refusals(owner):
    binding = owner.native_transport
    code, store = binding.logical_create()
    assert code == 0
    try:
        assert binding.logical_begin(store, ("context", "input", 0))[0] == LogicalCode.INVALID
        assert binding.logical_state(store) == (0, ())
        with pytest.raises(TypeError):
            binding.logical_begin(store, ("context", "input", True))
        assert binding.logical_prepare(store, ((("bad", 1, 5, (("input", 2),), (), (), False),), ()))[0] == LogicalCode.INVALID
        assert binding.logical_state(store) == (0, ())
    finally:
        assert binding.logical_retire(store)[0] == 0
    assert binding.logical_context(store, "unknown")[0] == LogicalCode.MISSING


def test_absent_native_logical_capability(owner):
    with pytest.raises(RuntimeError, match="logical-enabled"):
        native_logical_state(SimpleNamespace(), owner)


def test_turn_visibility_and_context_bundle_are_native_owned(backend):
    from pal.execution.logical_sessions import LogicalExecutionSessions
    reference = InMemoryLogicalExecutionState()
    portable_sessions = LogicalExecutionSessions(state_backend=reference)
    native_sessions = LogicalExecutionSessions(state_backend=backend)
    for sessions in (portable_sessions, native_sessions):
        assert sessions.projected_visible_results("turn") is None
        sessions.begin_turn(runtime_root=None, turn_id="turn", scope_key="scope", input_id="one")
        sessions.set_visible_results("turn", ())
        assert sessions.projected_visible_results("turn") == frozenset()
        sessions.set_visible_results("turn", ("a", "b", "a"))
        assert sessions.visible_results("turn") == frozenset({"a", "b"})
        sessions.begin_turn(runtime_root=None, turn_id="other", scope_key="scope", input_id="two")
        assert sessions.context_for_turn("turn").current_user_turn == 2
        assert sessions.context_for_turn("embedded").execution_lifetime_id == "local:embedded"
        sessions.forget_turn_context("other")
        sessions.clear_visible_results("turn")
        assert sessions.projected_visible_results("turn") is None
    assert backend.snapshot_bundle() == reference.snapshot_bundle()
    logical, contexts = backend.snapshot_bundle()
    prepared = backend.prepare_replacement(logical, turn_contexts=contexts)
    backend.set_visible_results("turn", frozenset({"late"}))
    with pytest.raises(NativeLogicalError, match="stale"):
        prepared.install()
    prepared = backend.prepare_replacement(logical, turn_contexts=contexts)
    prepared.install()
    assert backend.snapshot_bundle() == (logical, contexts)
    assert backend.projected_visible_results("turn") is None
