"""Failure tracking through the installed CLI, a private socket and a local model."""
from hashlib import sha256
import json
import os
import re
from pathlib import Path
import subprocess
import sys
from textwrap import dedent

import pytest

from tests.isolated_demo.developer.test_native_active_tools import (
    _message_texts, _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
)
from tests.native_service_fixture import installed_services
from tests.test_native_plugin_management import plugin_inspector  # noqa: F401
from tests.isolated_demo.developer.test_native_independent_legacy_wire import legacy_root  # noqa: F401


@pytest.mark.parametrize("unavailable", [False, True])
def test_installed_failure_window_and_snapshot_delivery(tmp_path, unavailable):
    root = tmp_path / "runtime"
    root.mkdir(mode=0o700)
    requests = []
    pending = []
    broken = False

    def respond(request):
        index = len(requests)
        requests.append(request)
        if broken:
            return {"error": {"message": "synthetic-private-body", "code": "unavailable"}}
        if pending:
            name, args = pending.pop()
            return _tool_calls_reply(f"read-{index}", [(f"inspect-{index}", name, args)])
        return _text_reply(f"done-{index}", "Checked.")

    def invoke(name, args):
        index = len(requests)
        pending.append((name, args))
        frames = _send_socket_turn(root / "pal.sock", "Inspect recent failures.", f"read-{index}")
        assert "Checked." in str(frames), frames
        msg, = [m for m in requests[-1]["messages"] if m.get("tool_call_id") == f"inspect-{index}"]
        return _message_texts({"messages": [msg]})

    def inspect(**args):
        return invoke("call_tool", {"name": "inspect_failure", "args": args})

    server, url = _start_model_server(respond)
    try:
        target = os.environ.get("PAL_NATIVE_FAILURE_MEMCHECK_DIR")
        evidence = Path(target) / ("partial" if unavailable else "full") if target else None
        with installed_services(root, url, "checklist", memcheck_dir=evidence):
            empty = json.loads(inspect())
            assert empty["reports_file"] == {"status": "not_needed", "reason": "no_recent_reports"}
            assert empty["latest_report_id"] is None and not empty["recent_diagnostics"]
            assert "invalid_arguments" in inspect(limit=1)
            start = len(requests)
            broken = True
            for index in range(1 if unavailable else 34):
                frames = _send_socket_turn(root / "pal.sock", "Test failure.", f"broken-{index}")
                assert frames[-1]["type"] == "error", frames
            broken = False
            assert len(requests) - start == (1 if unavailable else 34)
            if unavailable:
                directory = root / "data/result-snapshots"
                if directory.exists():
                    directory.rmdir()
                directory.write_text("occupied")
                partial = json.loads(inspect())
                assert partial["recent_report_count"] == 1 and len(partial["recent_diagnostics"]) == 1
                assert partial["diagnostics"]["partial"] and "reports_file" in partial["diagnostics"]["unavailable_sections"]
                assert partial["reports_file"]["status"] == "unavailable"
                assert "file_path" not in partial["reports_file"]
                assert directory.read_text() == "occupied"
                directory.unlink()
            text = inspect()
            if not unavailable:
                spill = re.search(r'\n\[spilled snapshot_id="([a-f0-9]{32})" total_bytes=(\d+)', text)
                assert spill and spill.start() == 5000 and "read_result_snapshot" in text
                offset, total = 0, int(spill[2])
                parts = []
                while offset < total:
                    page = json.loads(invoke("read_result_snapshot", {
                        "snapshot_id": spill[1], "offset": offset, "limit": 32768,
                    }))
                    assert page["offset"] == offset and page["total_bytes"] == total
                    assert 0 < len(page["content"]) <= 5000
                    assert page["bytes_read"] == len(page["content"].encode())
                    offset += page["bytes_read"]
                    assert page["eof"] == (offset == total)
                    parts.append(page["content"])
                text = "".join(parts)
            snapshot = json.loads(text)
            if unavailable:
                assert snapshot["recent_diagnostics"] == partial["recent_diagnostics"]
                assert not snapshot["diagnostics"]["partial"] and Path(snapshot["reports_file"]["file_path"]).exists()
                return
            assert snapshot["recent_report_count"] == 32, snapshot
            assert snapshot["report_limit"] == snapshot["returned_report_count"] == snapshot["omitted_report_count"] == 16
            items = snapshot["recent_diagnostics"]
            assert len({r["report_id"] for r in items}) == 16
            assert snapshot["latest_report_id"] == items[-1]["report_id"]
            assert all(r["subsystem"] == "llm" and not r["safe_to_retry"] and "evidence" not in r for r in items)
            ref = snapshot["reports_file"]
            path = Path(ref["file_path"])
            assert path.parent == root / "data/result-snapshots"
            assert path.stat().st_mode & 0o222 == 0 and ref["read_only"]
            data = path.read_bytes()
            assert ref["sha256"] == sha256(data).hexdigest() and ref["size_bytes"] == len(data)
            assert b"synthetic-private-body" not in data and "synthetic-private-body" not in str(snapshot)
            reports = json.loads(data)["reports"]
            assert [r["report_id"] for r in reports] == [r["report_id"] for r in items]
            assert all(r["evidence"]["submission"] == "submitted" and
                       r["evidence"]["primary"]["submission"] == "submitted" for r in reports)
            assert snapshot["recent_failure_count"] == 0
            assert "inspect_failure" not in {t["function"]["name"] for t in requests[0]["tools"]}
            assert all(request["tools"] == requests[0]["tools"] for request in requests)
    finally:
        server.shutdown()
        server.server_close()


def test_installed_empty_failure_matches_legacy(plugin_inspector, legacy_root):
    source = dedent("""
        import json, sys
        sys.path.insert(0, sys.argv[1])
        from pal.failure.capabilities import FailureIntrospectionProvider
        from pal.failure.runtime import FailureRuntime
        from pal.shared import IntrospectionCall
        provider = FailureIntrospectionProvider(FailureRuntime())
        print(json.dumps(provider.show(IntrospectionCall(name="inspect_failure")).structured))
    """)
    expected = json.loads(subprocess.check_output(
        [sys.executable, "-I", "-c", source, str(legacy_root / "src")], text=True, timeout=20,
    ))
    root, url, invoke, _ = plugin_inspector
    with installed_services(root, url, "checklist"):
        actual = json.loads(invoke("inspect_failure"))
        for item in (actual, expected):
            assert item["diagnostics"].pop("observed_at")
        assert actual == expected


def test_installed_failure_summary_matches_legacy(tmp_path, legacy_root):
    """Feed the exact stored report to the pinned summary renderer."""
    root = tmp_path / "runtime"
    root.mkdir(mode=0o700)
    requests = []

    def respond(request):
        requests.append(request)
        if len(requests) == 1:
            return {"error": {"message": "private", "code": "unavailable"}}
        if len(requests) == 2:
            return _tool_calls_reply("inspect", [("check", "call_tool", {"name": "inspect_failure"})])
        return _text_reply("checked", "Checked.")

    server, url = _start_model_server(respond)
    try:
        with installed_services(root, url, "checklist"):
            assert _send_socket_turn(root / "pal.sock", "Test failure.", "fail")[-1]["type"] == "error"
            assert "Checked." in str(_send_socket_turn(root / "pal.sock", "Inspect.", "inspect"))
            msg, = [m for m in requests[-1]["messages"] if m.get("tool_call_id") == "check"]
            actual = json.loads(_message_texts({"messages": [msg]}))
            source = dedent("""
                import json, sys
                sys.path.insert(0, sys.argv[1])
                from pal.failure.capabilities import FailureIntrospectionProvider
                from pal.failure.contracts import FailureReport
                from pal.failure.runtime import FailureRuntime
                from pal.shared import IntrospectionCall
                reports = [FailureReport(**r) for r in json.load(sys.stdin)["reports"]]
                provider = FailureIntrospectionProvider(FailureRuntime(recent_reports=reports))
                print(json.dumps(provider.show(IntrospectionCall(name="inspect_failure")).structured))
            """)
            payload = Path(actual["reports_file"]["file_path"]).read_text()
            expected = json.loads(subprocess.check_output(
                [sys.executable, "-I", "-c", source, str(legacy_root / "src")], text=True, input=payload, timeout=20,
            ))
            # This standalone legacy owner has no execution snapshot store.
            assert expected.pop("reports_file")["status"] == "unavailable"
            assert actual.pop("reports_file")["read_only"]
            assert expected.pop("diagnostics")["partial"]
            assert not actual.pop("diagnostics")["partial"]
            assert actual == expected
    finally:
        server.shutdown()
        server.server_close()
