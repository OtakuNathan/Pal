"""Exercise file authority tickets and the installed resident's observable batch contract."""
import hashlib
import os
from statistics import median
import time

import pytest

from pal.execution.file_tool_contracts import LogicalCode
from pal.execution.native_file_read import present_read, read_request
from pal.execution.native_logical_state import delivery_wire
from tests.isolated_demo.developer.test_native_active_tools import (
    _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
)
from tests.native_service_fixture import installed_services
from tests.test_native_facet_logical import logical_image  # noqa: F401


@pytest.mark.parametrize("width", (1, 2, 3, 4, 8))
@pytest.mark.parametrize("stop", (None, 0, 2))
def test_overlapping_sources_ordered_delivery(logical_image, tmp_path, width, stop):
    if stop is not None:
        stop = min(stop, width - 1)
    owner = logical_image("scope")
    assert owner.begin("turn", 5)[0] == 0
    slots = []
    for i in range(width):
        path = tmp_path / str(i)
        content = f"slot-{i}\n".encode() * (30000 if i == 0 else 4)
        path.write_bytes(content)
        assert owner.set_snapshot(str(path), "0" * 64, 4, True, False) == 0
        request = read_request(1, path, session="scope", offset=1, blocks=((1, 2000),),
                               multi=False, defer=True, cache_visible=None, display_visible=None)
        code, ticket, _ = owner.start_read(request)
        assert code == 0 and ticket
        slots.append((path, ticket, hashlib.sha256(content).hexdigest()))

    assert owner.close() == LogicalCode.FULL
    for i, (path, ticket, digest) in enumerate(slots):
        cancel = stop is not None and i >= stop
        deadline = time.monotonic() + 5
        while (reply := owner.poll_read(ticket, cancel)) is None:
            assert time.monotonic() < deadline
            time.sleep(0.0001)
        assert owner.poll_read(ticket, False) == (LogicalCode.MISSING, None)
        assert reply[0] == 0 and owner.grant(str(path), digest, None) == (0, None)
        if cancel:
            assert reply[1][-1]
            continue
        result = present_read(path, *reply)
        assert f"slot-{i}" in result.llm_text and result.context_delivery
        delivery = delivery_wire({**result.context_delivery, "result_id": f"r{i}"})
        assert delivery is not None and owner.record(delivery)[0] == 0
        assert owner.grant(str(path), digest, None)[1] is not None
    assert owner.close() == 0


@pytest.mark.parametrize("provider", ["execution"] + (["shell"] if os.environ.get("PAL_TEST_SHELL_NATIVE") == "1" else []))
def test_resident_read_edit_read_barrier(tmp_path, provider):
    path = tmp_path / "target"
    path.write_text("before-edit\n")
    other = tmp_path / "other"
    other.write_text("independent\n")
    calls = [
        ("a", "read_file", {"file_path": str(path)}),
        ("b", "read_file", {"file_path": str(other)}),
        ("c", "read_file", {"file_path": str(tmp_path / "missing")}),
        ("d", "edit_file", {"file_path": str(path), "edits": [{"old_string": "before-edit", "new_string": "after-edit"}]}),
        ("e", "read_file", {"file_path": str(path)}),
        ("f", "read_file", {"file_path": str(other)}),
    ]
    # A later read in the same batch cannot authorize an earlier overwrite.
    calls.insert(0, ("unproven", "write_file", {"file_path": str(path), "content": "bad"}))
    sent = []

    def reply(payload):
        sent.append(payload)
        return _tool_calls_reply("first", calls) if len(sent) == 1 else _text_reply("second", "ok")

    server, url = _start_model_server(reply)
    try:
        root = tmp_path / "private"
        with installed_services(root, url, execution=provider == "execution", shell_execution=provider == "shell"):
            frames = _send_socket_turn(root / "pal.sock", "exercise ordered reads")
            assert frames[-1]["type"] == "llm_done", frames
    finally:
        server.shutdown()
        server.server_close()
    assert len(sent) == 2
    results = [m for m in sent[1]["messages"] if m["role"] == "tool"]
    assert [m["tool_call_id"] for m in results] == [c[0] for c in calls]
    texts = ["".join(part["text"] for part in result["content"]) for result in results]
    assert "NOT_READ" in texts.pop(0)
    assert "before-edit" in texts[0]
    assert "independent" in texts[1]
    assert "File not found" in texts[2] and "FILE_NOT_FOUND" in texts[2] and "missing" in texts[2]
    assert "+after-edit" in texts[3]
    assert path.read_text() == "after-edit\n"
    assert other.read_text() == "independent\n"
    for text in texts[4:]:
        assert "File unchanged" in text and "before-edit" not in text


def _probe(logical_image, paths, mode):
    owner = logical_image("scope")
    assert owner.begin("turn", 3)[0] == 0
    requests = []
    for path in paths:
        assert owner.set_snapshot(str(path), "0" * 64, 2000, True, False) == 0
        requests.append(read_request(
            1, path, session="scope", offset=1, blocks=((1, 2000),),
            multi=False, defer=True, cache_visible=None, display_visible=None,
        ))
    width = 1 if mode == "serial" else 4
    codes = []
    start = time.monotonic()
    for offset in range(0, len(requests), width):
        pending = []
        for request in requests[offset:offset + width]:
            code, ticket, _ = owner.start_read(request)
            assert code == 0 and ticket
            pending.append(ticket)
        while pending:
            assert time.monotonic() - start < 10
            for ticket in pending[:] if mode == "unordered" else pending[:1]:
                reply = owner.poll_read(ticket, False)
                if reply is not None:
                    codes.append(reply[0])
                    pending.remove(ticket)
            if pending:
                time.sleep(0.00001)
    elapsed = time.monotonic() - start
    assert len(codes) == len(paths)
    assert owner.close() == 0
    return elapsed, codes


@pytest.mark.parametrize("size", (4096, 65536, 1048576))
def test_snapshot_publication_probe(logical_image, tmp_path, size):
    paths = [tmp_path / str(i) for i in range(8)]
    for path in paths:
        path.write_bytes((b"a" * 63 + b"\n") * (size // 64))
    for mode in ("serial", "ordered", "unordered"):
        runs = [_probe(logical_image, paths, mode) for _ in range(10)]
        codes = [code for _, batch in runs for code in batch]
        # The negative control is timing dependent. Never require a race.
        allowed = {0, LogicalCode.STALE} if mode == "unordered" else {0}
        assert set(codes) <= allowed
        print(size, mode, "median_us", round(median(t for t, _ in runs) * 1e6),
              "stale", codes.count(LogicalCode.STALE))


def _poll(poll, ticket, cancel=False):
    deadline = time.monotonic() + 10
    while (reply := poll(ticket, cancel)) is None:
        assert time.monotonic() < deadline
        time.sleep(.0001)
    return reply


def _request(path, scope="scope"):
    return read_request(1, path, session=scope, offset=1, blocks=((1, 2000),),
                        multi=False, defer=True, cache_visible=None, display_visible=None)


def test_window_authority_and_reuse(logical_image, tmp_path):
    owner = logical_image("scope")
    assert owner.begin("turn", 5)[0] == 0
    paths = [tmp_path / str(i) for i in range(4)]
    for i, path in enumerate(paths):
        path.write_text(f"source-{i}\n")
        assert owner.set_snapshot(str(path), "0" * 64, 4, True, False) == 0
    requests = tuple(map(_request, paths))
    assert owner.start_sources("b", 0, requests + requests)[0] == LogicalCode.INVALID
    assert owner.start_sources("b", 0, (requests[0], _request(paths[1], "other")))[0] == LogicalCode.INVALID
    code, ticket, _, windowed = owner.start_sources("b", 0, requests)
    assert code == 0 and ticket and windowed
    assert owner.close() == LogicalCode.FULL
    assert owner.claim_read("b", 0, requests[0])[0] == LogicalCode.FULL
    assert _poll(owner.poll_sources, ticket) == 0
    assert owner.poll_sources(ticket, False) == LogicalCode.MISSING
    assert owner.claim_read("b", 1, requests[1])[0] == LogicalCode.STALE
    assert owner.claim_read("other", 0, requests[0])[0] == LogicalCode.STALE
    assert owner.claim_read("b", 0, requests[1])[0] == LogicalCode.STALE
    for i, path in enumerate(paths):
        path.unlink()  # all four source observations already joined
        assert owner.begin("turn", 5)[0] == 0
        assert owner.start_sources("b", i, requests[i:]) == (0, 0, -1, True)
        code, job, _ = owner.claim_read("b", i, requests[i])
        assert code == 0 and job
        result = present_read(path, *_poll(owner.poll_read, job))
        assert f"source-{i}" in result.llm_text
        digest = hashlib.sha256(f"source-{i}\n".encode()).hexdigest()
        assert owner.grant(str(path), digest, None) == (0, None)
        delivery = delivery_wire({**result.context_delivery, "result_id": f"r{i}"})
        assert owner.record(delivery)[0] == 0
        assert owner.grant(str(path), digest, None)[1] is not None
    assert owner.claim_read("b", 3, requests[3])[0] == LogicalCode.MISSING
    assert owner.close() == 0


def test_window_cancel_and_large_file_deferral(logical_image, tmp_path):
    owner = logical_image("scope")
    assert owner.begin("turn", 5)[0] == 0
    small, large = tmp_path / "small", tmp_path / "large"
    small.write_text("small")
    large.write_bytes(b"x" * (1024 * 1024 + 1))
    requests = (_request(small), _request(large))
    for i in range(10):
        code, ticket, _, windowed = owner.start_sources("b", 0, requests)
        assert code == 0 and ticket and windowed
        assert _poll(owner.poll_sources, ticket, True) == LogicalCode.CLOSED
        assert owner.claim_read("b", 0, requests[0])[0] == LogicalCode.MISSING
    ticket = owner.start_sources("b", 0, requests)[1]
    assert _poll(owner.poll_sources, ticket) == 0
    large.write_text("later")
    for i, path in enumerate((small, large)):
        job = owner.claim_read("b", i, requests[i])[1]
        assert path.read_text() in present_read(path, *_poll(owner.poll_read, job)).llm_text
    assert owner.close() == 0
