"""Differential tests for the installed, isolated Execution store."""
import os
from pathlib import Path
import random
import sys

import pytest

from pal.execution import facet_logical
from pal.execution.file_tool_contracts import LogicalCode, NativeLogicalError
from pal.execution.session_state import FileDeliveryManifest, FileDeliverySpan, InMemoryLogicalExecutionState


@pytest.fixture
def logical_image(monkeypatch):
    prefix = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if prefix:
        monkeypatch.setattr(facet_logical, "installed_executable", lambda: Path(prefix) / "bin/pal-native")
    elif build := os.environ.get("PAL_NATIVE_MODEL_BUILD"):
        location = Path(build).absolute() / "libpal_native_python_channel_image.so"
        monkeypatch.setattr(sys, "_pal_language_image", str(location), raising=False)
    elif not facet_logical.installed_executable().is_file():
        pytest.skip("native execution image requires a built prefix")
    facet_logical.installed_authority.cache_clear()
    try:
        yield facet_logical.installed_authority()
    finally:
        facet_logical.installed_authority.cache_clear()


def test_embedded_image_never_searches_another_prefix(logical_image, tmp_path, monkeypatch):
    monkeypatch.setattr(sys, "_pal_language_image", str(tmp_path / "language.so"), raising=False)
    facet_logical.installed_authority.cache_clear()
    with pytest.raises(ImportError, match="Missing installed execution logical"):
        facet_logical.FacetLogicalState()


def test_store_isolation_strict_conversion_and_retirement(logical_image):
    a, b = logical_image("same"), logical_image("same")
    evidence = ("r", "file", "digest", 1, ((1, 1, 0, 2, 2),), False, True, "read", "", (), ())
    for owner in (a, b):
        assert owner.begin("t", 5) == (0, ("same", "t", 1, 5))
        with pytest.raises(TypeError):
            owner.begin("other", True)
        for bad in [(), (True,) * 11, (*evidence[:4], ((1, 2),), *evidence[5:]),
                    (*evidence[:3], 2**64, *evidence[4:]), (*evidence[:5], 0, *evidence[6:])]:
            with pytest.raises(TypeError):
                owner.record(bad)
        assert owner.grant("file", "digest", None) == (0, None)
    assert a.record(evidence)[0] == 0
    assert a.grant("file", "digest", None)[1][-1] == ("r",)
    assert b.grant("file", "digest", None) == (0, None)
    assert a.close() == a.close() == 0
    assert a.record(evidence) == (LogicalCode.CLOSED, None)
    assert a.grant("file", "digest", None) == (LogicalCode.CLOSED, None)
    assert b.begin("next", 5)[1][2] == 2
    assert b.close() == 0


def test_mixed_delivery_history_matches_python(logical_image):
    reference = InMemoryLogicalExecutionState()
    store = facet_logical.FacetLogicalState()
    owners = (reference, store)
    rng = random.Random(20261213)
    scope = dict(execution_lifetime_id="same")
    def begin(turn):
        return [owner.begin_turn(turn_id=turn, input_id=turn, retention_user_turns=4, **scope) for owner in owners]

    try:
        first = begin("start")
        assert first[0] == first[1]
        for i in range(450):
            key = rng.choice(("a", "b"))
            digest = rng.choice(("before", "after"))
            query = dict(file_key=key, **scope)
            op = rng.randrange(6)
            if op == 0:
                results = begin(str(rng.randrange(30)))
                assert results[0] == results[1]
            elif op == 1:
                for owner in owners:
                    owner.invalidate_file(**query)
            elif op == 2:
                for owner in owners:
                    owner.set_file_snapshot(**query, digest=digest, total_lines=3, complete=i % 2 == 0)
            else:
                line = rng.randrange(1, 4)
                start = rng.randrange(4)
                span = FileDeliverySpan(0, 6 - start, line, line, start, 6, 6)
                manifest = FileDeliveryManifest(file_key=key, digest=digest, total_lines=3,
                    spans=(span,), operation=rng.choice(("read", "edit", "write")), before_digest="before",
                    inherited_ranges=((1, 2),) if i % 3 == 0 else (),
                    parent_result_ids=("r1",) if i % 4 == 0 else ())
                data = dict(manifest.to_dict(), result_id=f"r{i % 13}")
                recorded = [owner.record_delivery(**scope, delivery=data) for owner in owners]
                assert recorded[0] == recorded[1]
            for selected in (digest, ""):
                args = dict(query, digest=selected)
                assert store.file_snapshot(**args) == reference.file_snapshot(**args), i
                for visible in (None, frozenset(), frozenset({"r1", "r4"})):
                    assert store.file_grant(**args, visible_result_ids=visible) == reference.file_grant(
                        **args, visible_result_ids=visible), i
        with pytest.raises(RuntimeError, match="lifetime"):
            store.invalidate_file(execution_lifetime_id="other", file_key="a")
    finally:
        for owner in owners:
            owner.close()
    with pytest.raises(NativeLogicalError) as retired:
        store.file_grant(**scope, file_key="a", digest="")
    assert retired.value.code is LogicalCode.CLOSED


def test_facet_reads_match_reference_and_drain(logical_image, tmp_path):
    import asyncio
    from pal.execution.file_read import FileReadTool

    state = facet_logical.FacetLogicalState()
    state.begin_turn(turn_id="turn", execution_lifetime_id="session", input_id="turn", retention_user_turns=5)

    async def compare(index, payload, offset, limit):
        path = tmp_path / f"read-{index}"
        if payload is not None:
            path.write_bytes(payload)
        expected = FileReadTool(defer_delivery=True).invoke(dict(file_path=str(path), offset=offset, limit=limit))
        result = await state.read_view(path, session="session", offset=offset, blocks=((offset, limit),),
                                       multi=False, defer=True, cache_visible=None, display_visible=None)
        assert result == expected

    async def run():
        await asyncio.gather(*(compare(i, payload, offset, 2)
                               for i, (payload, offset) in enumerate(
                                   (payload, offset) for payload in (
                                       None, b"", b"abc", b"\xff\xff", b"\xef\xbb\xbfhello\r\nworld\n",
                                       "甲\n乙\n丙\n丁".encode(), b"x" * 40000,
                                   ) for offset in (1, 2, 10**30))))
        state.close()

    asyncio.run(run())


def test_native_read_ticket_cancellation_scope_and_consumption(logical_image, tmp_path):
    import time
    from pal.execution.native_file_read import read_request

    owner = logical_image("scope")
    path = tmp_path / "read"
    path.write_text("visible only after delivery")
    owner.begin("input", 2)
    request = read_request(1, path, session="scope", offset=1, blocks=((1, 5),),
                           multi=False, defer=False, cache_visible=None, display_visible=None)
    for bad in ((1, b"other", *request[2:]), (*request[:3], "different", *request[4:])):
        assert owner.start_read(bad)[0] == LogicalCode.INVALID
    code, ticket, _ = owner.start_read(request)
    assert code == 0 and ticket
    assert owner.close() == LogicalCode.FULL
    deadline = time.monotonic() + 5
    while (receipt := owner.poll_read(ticket, True)) is None:
        assert time.monotonic() < deadline
        time.sleep(0.001)
    assert receipt[0] == 0 and receipt[1][-1]
    assert owner.poll_read(ticket, False) == (LogicalCode.MISSING, None)
    assert owner.snapshot(str(path), "") == (0, None)
    assert owner.close() == 0
    assert owner.start_read(request)[0] == LogicalCode.CLOSED


def test_facet_multirange_and_cancelled_waiter(logical_image, tmp_path):
    import asyncio
    from pal.execution.file_read import FileReadTool

    path = tmp_path / "multi"
    path.write_text("one\ntwo\nthree\nfour\nfive\n")
    blocks = ((4, 2), (1, 2), (2, 1), (100, 1))
    expected = FileReadTool(defer_delivery=True).invoke(
        dict(file_path=str(path), ranges=[dict(offset=a, limit=b) for a, b in blocks]))
    state = facet_logical.FacetLogicalState()
    state.begin_turn(turn_id="turn", execution_lifetime_id="session", input_id="turn", retention_user_turns=5)

    async def read():
        return await state.read_view(path, session="session", offset=1, blocks=blocks, multi=True,
                                     defer=True, cache_visible=None, display_visible=None)

    async def run():
        assert await read() == expected
        path.write_bytes(b"line\n" * 500000)
        task = asyncio.create_task(read())
        await asyncio.sleep(0)
        assert task.cancel()
        with pytest.raises(asyncio.CancelledError):
            await task
        state.close()  # Refuses a pending native job.

    asyncio.run(run())


@pytest.mark.parametrize("action,options,change", [
    ("write", {}, {"content": "首行\r\n末尾😀"}),
    ("write", {"limit": 1}, {"content": "refuse partial"}),
    ("edit", {}, {"edits": [{"old_string": "two", "new_string": "中\nnew"},
                           {"old_string": "missing", "new_string": "fail"}]}),
    ("edit", {"limit": 1}, {"edits": [{"old_string": "two", "new_string": "forbidden"}]}),
    ("edit", {}, {"edits": [{"old_string": "one", "new_string": "two"},
                            {"old_string": "two", "new_string": "one"}]}),
    ("edit", {}, {"edits": [{"old_string": "one", "new_string": "first"},
                            {"old_string": "on", "new_string": "overlap"}]}),
])
def test_facet_change_matches_python(logical_image, tmp_path, action, options, change):
    import asyncio
    from pal.execution.file_capabilities import FileEditTool, FileWriteTool, _FacetEditTool, _FacetWriteTool
    from pal.execution.file_read import FileReadTool
    from pal.execution.file_state import SessionFileStateCache

    path = tmp_path / "源.txt"
    values = []
    for native in (False, True):
        path.write_bytes(b"one\ntwo\nthree\n")
        state = facet_logical.FacetLogicalState() if native else InMemoryLogicalExecutionState()
        context = state.begin_turn(turn_id="turn", execution_lifetime_id="scope", input_id="turn", retention_user_turns=5)
        delivery = FileReadTool(defer_delivery=True).invoke({"file_path": str(path), **options}).context_delivery
        state.record_delivery(execution_lifetime_id="scope", delivery=dict(delivery, result_id="read-1"))
        cache = SessionFileStateCache(backend=state, context=context, visible_result_ids=frozenset({"read-1"}))
        editor, writer = (_FacetEditTool, _FacetWriteTool) if native else (FileEditTool, FileWriteTool)
        tool = (editor if action == "edit" else writer)(cache=cache)
        result = asyncio.run(tool.ainvoke({"file_path": str(path), **change}))
        values.append((result, path.read_bytes()))
        if native:
            state.close()
    assert values[1] == values[0]


@pytest.mark.parametrize("fault", ["projection", "render", "protected"])
def test_facet_change_preserves_applied_receipt(logical_image, tmp_path, fault):
    import asyncio
    from pal.execution.file_state import file_commit_port
    from pal.execution.tool_facade import EffectOutcome, RetryDirective, ToolExecutionError

    state = facet_logical.FacetLogicalState()
    state.begin_turn(turn_id="turn", execution_lifetime_id="scope", input_id="turn", retention_user_turns=5)
    authority = state._bound("scope")
    path = tmp_path / "new"
    calls = []

    class LostProjection:
        def __getattr__(self, name):
            return getattr(authority, name)

        def poll_change(self, ticket, cancel):
            value = authority.poll_change(ticket, cancel)
            if value is not None and fault == "projection":
                raise MemoryError("injected failed result conversion")
            return value

        def finish_change(self, *args):
            authority.finish_change(*args)
            raise MemoryError("injected lost host completion")

    def host(target, **fields):
        calls.append(target)
        assert fields["expected_content"] is None
        target.write_text(fields["new_content"])

    def render(result):
        raise MemoryError("injected failed presentation")

    state._store = LostProjection()
    token = file_commit_port.set(host if fault == "protected" else None)
    try:
        with pytest.raises(ToolExecutionError) as error:
            asyncio.run(state.change(path, session="scope", visible=None, present=render, content="replacement"))
        assert error.value.effect_receipt.outcome == EffectOutcome.APPLIED
        assert error.value.retry == RetryDirective.DO_NOT_RETRY
        assert path.read_text() == "replacement"
        assert calls == ([path] if fault == "protected" else [])
    finally:
        file_commit_port.reset(token)
        state.close()


def test_protected_change_never_commits_locally_or_replays(logical_image, tmp_path):
    import time

    owner = logical_image("scope")
    owner.begin("turn", 2)
    path = tmp_path / "protected"
    request = ("scope", str(path), os.fsencode(tmp_path), 3, None, False, b"new", (), True)

    def prepare():
        code, ticket, _ = owner.start_change(request)
        assert code == 0 and ticket
        deadline = time.monotonic() + 5
        while (result := owner.poll_change(ticket, False)) is None:
            assert time.monotonic() < deadline
            time.sleep(0.001)
        assert result[:2] == (0, None)
        assert result[2][3][2] == b"new"
        assert owner.poll_change(ticket, False) == (LogicalCode.MISSING, None, None)
        return ticket, result[2][0]

    first, a = prepare()
    second, b = prepare()
    assert owner.finish_change(first, a, 0, True)[0] == LogicalCode.INVALID
    assert owner.claim_change(first, b)[0] == LogicalCode.INVALID
    assert owner.claim_change(first, a) == (0, (True, None))
    assert owner.claim_change(first, a)[0] == LogicalCode.INVALID
    assert owner.claim_change(second, b) == (0, (True, None))
    unclaimed, _ = prepare()
    assert owner.take_change_effect(unclaimed)[1][6] is False
    assert owner.finish_change(first, b, 0, True)[0] == LogicalCode.INVALID
    assert owner.close() == LogicalCode.FULL
    assert owner.finish_change(first, a, 2, False)[1][3][3:7] == (False, False, 0, False)
    assert owner.finish_change(first, a, 0, True)[0] == LogicalCode.MISSING
    assert owner.take_change_effect(first)[1][6] is False
    assert owner.take_change_effect(first) == (LogicalCode.MISSING, None)
    # Losing an admitted host receipt cannot prove that no effect occurred.
    assert owner.take_change_effect(second)[1][3:7] == (False, False, 0, True)
    assert owner.finish_change(second, b, 0, True)[0] == LogicalCode.MISSING
    assert not path.exists()
    assert owner.close() == 0


def test_cancel_change_before_admission_never_dispatches_commit(logical_image, tmp_path):
    import time

    owner = logical_image("scope")
    owner.begin("turn", 2)
    path = tmp_path / "not-created"
    for helper in (False, True):
        request = ("scope", str(path), os.fsencode(tmp_path), 0, None, False, b"new", (), helper)
        code, ticket, _ = owner.start_change(request)
        assert code == 0
        assert owner.take_change_effect(ticket) == (LogicalCode.FULL, None)
        deadline = time.monotonic() + 5
        while (result := owner.poll_change(ticket, True)) is None:
            assert time.monotonic() < deadline
            time.sleep(0.001)
        assert result[0] == 0 and result[1][3][5] and result[2] is None
        assert not owner.take_change_effect(ticket)[1][6]
        assert not path.exists()
    assert owner.close() == 0


@pytest.mark.skipif(not Path("/proc/self/fd").is_dir(), reason="requires procfs to observe the commit worker")
def test_cancel_after_commit_started_returns_the_physical_effect(logical_image, tmp_path, monkeypatch):
    import asyncio
    import fcntl
    import tempfile
    from pal.execution.file_state import _mutation_lock_bucket, file_cache_key
    from pal.execution.tool_facade import EffectOutcome, RetryDirective, ToolExecutionError

    state = facet_logical.FacetLogicalState()
    state.begin_turn(turn_id="turn", execution_lifetime_id="scope", input_id="turn", retention_user_turns=5)
    path = tmp_path / "during-commit"
    monkeypatch.setattr(tempfile, "tempdir", str(tmp_path))
    bucket = _mutation_lock_bucket(file_cache_key(path))
    lock_path = tmp_path / "pal-file-locks" / f"bucket-{bucket:03d}.lock"
    lock_path.parent.mkdir()

    async def run():
        with lock_path.open("wb") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            task = asyncio.create_task(state.change(path, session="scope", visible=None, content="new",
                                                    present=lambda _: pytest.fail("cancelled change rendered as success")))
            try:
                deadline = asyncio.get_running_loop().time() + 5
                while True:
                    opened = 0
                    for fd in Path("/proc/self/fd").iterdir():
                        try:
                            opened += os.readlink(fd) == str(lock_path)
                        except FileNotFoundError:
                            pass
                    if opened >= 2:
                        break
                    assert not task.done() and asyncio.get_running_loop().time() < deadline
                    await asyncio.sleep(.001)
                task.cancel()
                await asyncio.sleep(0)
                assert not task.done() and not path.exists()
            finally:
                fcntl.flock(lock, fcntl.LOCK_UN)
            with pytest.raises(ToolExecutionError) as failure:
                await asyncio.wait_for(task, 5)
            assert failure.value.error_code == "FILE_CANCELLED"
            assert failure.value.effect_receipt.outcome == EffectOutcome.APPLIED
            assert failure.value.retry == RetryDirective.DO_NOT_RETRY
            assert failure.value.details["directory_synced"] and path.read_text() == "new"
        state.close()

    asyncio.run(run())
