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
