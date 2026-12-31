"""Exercise installed provider replacement through the resident's management route."""
import json
import os
from pathlib import Path
import tempfile

import pytest

from tests.isolated_demo.developer.test_native_active_tools import (
    _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
)
from tests.native_service_fixture import ServiceDiagnostics, installed_services


pytestmark = pytest.mark.skipif(os.getenv("PAL_TEST_SHELL_NATIVE") != "1", reason="requires installed enhanced Shell")


def _frozen_prefix(request):
    # Preserve property order, including nested schema and example keys.
    messages = request["messages"]
    first_user = next(i for i, item in enumerate(messages) if item["role"] == "user")
    assert first_user or request.get("instructions")
    return json.dumps([request.get("instructions"), messages[:first_user], request["tools"]],
                      ensure_ascii=False, separators=(",", ":")).encode()


@pytest.mark.parametrize("case", ["normal", "busy", "disabled", "authority", "cas", "budget"])
def test_execution_provider_switch(case):
    busy = case == "busy"
    prefix = Path(os.environ["PAL_NATIVE_RELEASE_TEST_PREFIX"])
    site, = prefix.glob("lib/python*/site-packages")
    manifest = Path(os.environ.get("PAL_TEST_SHELL_PACKAGE", str(site))) / "plugin.toml"
    seen = []

    def declare(root, _db):
        dest = root / "plugins/community/remote/plugin.toml"
        dest.parent.mkdir(parents=True)
        source = manifest.read_text()
        if case == "disabled":
            source = source.replace("enabled_by_default = true", "enabled_by_default = false")
        dest.write_text(source)

    def manage(operation):
        return "call_tool", {"alias": "manage_plugin", "arguments": {"name": "remote", "operation": operation}}

    def shell(word):
        return "run_shell", {"cmd": f"printf {word}"}

    actions = [shell("enhanced"), manage("detach"), shell("basic"), manage("attach"), shell("again"),
               manage("reload"), shell("reloaded")]

    if case == "budget":
        limited = ("run_shell", {"cmd": "printf 1234567890", "max_output_chars": 3})
        actions = [limited, manage("detach"), limited, manage("attach"), limited, manage("reload"), limited]
    if case == "disabled":
        actions = [shell("basic"), manage("enable"), shell("again"), manage("disable"), shell("basic")]
    if busy:
        actions = [shell("quick"), ("run_shell", {"cmd": "sleep 2; printf done", "wait_ms": 1}), manage("detach"), shell("retained")]

    def model(request):
        index = len(seen)
        seen.append(request)
        if index < len(actions):
            name, args = actions[index]
            return _tool_calls_reply(f"step{index}", [(f"call{index}", name, args)])
        return _text_reply("end", "Done.")

    server, url = _start_model_server(model)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            if case in {"authority", "cas"}:
                path = root / "target"
                path.write_text("before-edit\n")
                read = "read_file", {"file_path": str(path)}

                def edit(old, new):
                    return "edit_file", {"file_path": str(path), "edits": [{"old_string": old, "new_string": new}]}

                actions = [read, manage("detach"), edit("before-edit", "basic-edit"), read,
                           manage("attach"), edit("basic-edit", "enhanced-edit")]
                if case == "cas":
                    other = root / "other"
                    other.write_text("untouched")
                    write = lambda dest, text: ("write_file", {"file_path": str(dest), "content": text})
                    actions = [edit("before-edit", "basic-edit"), edit("stale", "forbidden"),
                               write(other, "forbidden"), read, manage("detach"), write(path, "before-edit"),
                               read, manage("attach"), write(path, "verified")]
            evidence = os.environ.get("PAL_USB_MEMCHECK") if case == "normal" else None
            with installed_services(root, url, management=True, shell_execution=True, channel_fixture=declare,
                                    memcheck_dir=Path(evidence) if evidence else None) as proc:
                frames = _send_socket_turn(root / "pal.sock", "Test the provider switch.")
                assert "Done." in "".join(frame.get("text") or "" for frame in frames), frames
                assert proc.poll() is None
            assert len(seen) == len(actions) + 1
            assert len({_frozen_prefix(request) for request in seen}) == 1
            replies = [m["content"] for m in seen[-1]["messages"] if m["role"] == "tool"]
            assert len(replies) == len(actions)
            if case == "authority":
                assert path.read_text() == "enhanced-edit\n", replies
            if case == "cas":
                assert path.read_text() == "verified" and other.read_text() == "untouched", replies
                assert "NOT_READ" in json.dumps(replies[2])
                assert "No changes applied" in json.dumps(replies[1])
                for i in (0, 5, 8):
                    assert "Done" in json.dumps(replies[i]), replies[i]
                assert "basic-edit" in json.dumps(replies[3])
                return
            for step, (reply, (action, args)) in enumerate(zip(replies, actions, strict=True)):
                text = reply if isinstance(reply, str) else "".join(part["text"] for part in reply)
                if action == "call_tool":
                    if busy:
                        assert "busy" in text.lower(), text
                    else:
                        receipt, end = json.JSONDecoder().raw_decode(text)
                        remainder = text[end:]
                        assert not remainder or remainder.startswith("\n\nNext:"), text
                        assert receipt["status"] == "ok", (args, text)
                        assert receipt["attached"] == (args["arguments"]["operation"] not in {"detach", "disable"})
                elif case == "budget":
                    assert text.find("\n[spilled snapshot_id=") == 3, (step, action, text)
                elif action == "read_file":
                    assert "before-edit" in text or "basic-edit" in text or "File unchanged" in text, text
                elif action == "edit_file":
                    assert text == "Done", text
                elif "wait_ms" in args:
                    assert "[Shell status]" in text and "Status: running" in text, text
                    session_id = int(text.split("session_id=", 1)[1].split(".", 1)[0])
                    assert 'call_tool(' in text and 'name="read_shell_session"' in text
                    assert f'"session_id":{session_id}' in text
                    assert "Tool result metadata:" not in text and '"details"' not in text
                else:
                    word = args["cmd"].split()[-1]
                    assert word in text, text
                    assert "next_tool_hints" not in text and "affordances" not in text, text
                    assert "Tool result metadata:" not in text, text
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.parametrize("fault", ["crash", "incompatible"])
def test_execution_override_isolation(fault):
    from tests.isolated_demo.developer.test_native_active_tools import _message_texts
    import signal
    import sys
    import time

    if sys.platform != "linux":
        pytest.skip("checks child ownership through procfs")
    prefix = Path(os.environ["PAL_NATIVE_RELEASE_TEST_PREFIX"])
    site, = prefix.glob("lib/python*/site-packages")
    manifest = Path(os.environ.get("PAL_TEST_SHELL_PACKAGE", str(site))) / "plugin.toml"
    seen = []
    resource = None

    def declare(root, _db):
        dest = root / "plugins/community/remote/plugin.toml"
        dest.parent.mkdir(parents=True)
        dest.write_bytes(manifest.read_bytes())

    def model(request):
        i = len(seen)
        seen.append(request)
        if i == 0 and fault == "incompatible":
            assert resource is not None
            resource.write_bytes(resource.read_bytes() + b" ")
            return _tool_calls_reply("reload", [("reload", "call_tool", {"alias": "manage_plugin", "arguments": {
                "name": "remote", "operation": "reload",
            }})])
        if fault == "crash" and i == 0:
            return _tool_calls_reply("held", [("held", "run_shell", {"cmd": f"touch {marker}"})])
        if fault == "crash" and i == 1:
            assert "provider_unavailable" in json.dumps(request["messages"][-1])
            assert not marker.exists()
            return _tool_calls_reply("repair", [("repair", "call_tool", {"alias": "manage_plugin", "arguments": {
                "name": "remote", "operation": "attach",
            }})])
        if fault == "crash" and i == 2:
            assert '"status":"ok"' in _message_texts(request)
            # Only the enhanced provider can supply a terminal. Check the actual
            # device at the command's stdout, independent of receipt decoration.
            return _tool_calls_reply("test", [("test", "run_shell", {
                "tty": True, "cmd": f"test -t 1 && touch {marker} && printf 'RE%s' STORED",
            })])
        if i == 1 and fault == "incompatible":
            return _tool_calls_reply("test", [("test", "run_shell", {"cmd": f"touch {marker}; printf marker"})])
        if i == 2 and fault == "incompatible":
            assert not marker.exists()
            assert "provider_unavailable" in json.dumps(request["messages"][-1])
            assert resource is not None
            resource.write_bytes(resource.read_bytes()[:-1])
            return _tool_calls_reply("repair", [("repair", "call_tool", {"alias": "manage_plugin", "arguments": {
                "name": "remote", "operation": "attach",
            }})])
        if i == 3 and fault == "incompatible":
            return _tool_calls_reply("fresh", [("fresh", "run_shell", {
                "tty": True, "cmd": "test -t 1 && printf 'RE%s' COVERED",
            })])
        return _text_reply("done", "Checked.")

    server, url = _start_model_server(model)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            marker = root / "invoked"
            resource = root / "plugins/community/remote/pal_shell_native/native_direct.json"
            receipts = ServiceDiagnostics()
            with installed_services(root, url, management=True, shell_execution=True, channel_fixture=declare, live_diagnostics=receipts) as proc:
                def worker():
                    children = {Path("/proc") / pid for node in Path(f"/proc/{proc.pid}/task").glob("*/children")
                                for pid in node.read_text().split()}
                    workers = {Path("/proc") / pid for child in children
                               for node in (child / "task").glob("*/children") for pid in node.read_text().split()}
                    child, = [item for item in workers if (item / "exe").resolve().name == "pal-shell-local-worker"]
                    assert (child / "exe").resolve().is_relative_to(root)
                    return int(child.name)

                if fault == "crash":
                    before = worker()
                    os.kill(before, signal.SIGKILL)
                    receipts.wait("plugin remote routes withdrawn", deadline=time.monotonic() + 10)
                    assert not Path(f"/proc/{before}").exists() and not seen
                frames = _send_socket_turn(root / "pal.sock", "Check the provider.")
                assert "Checked." in "".join(frame.get("text") or "" for frame in frames), frames
                assert proc.poll() is None
                assert len({_frozen_prefix(request) for request in seen}) == 1
                answer = seen[-1]["messages"][-1]
                assert answer["role"] == "tool"
                output = "".join(part["text"] for part in answer["content"])
                if fault == "crash":
                    assert worker() != before and marker.exists()
                    assert answer["tool_call_id"] == "test" and "RESTORED" in output, answer
                else:
                    assert "contract mismatch" in json.dumps(seen[1]["messages"][-1])
                    assert not marker.exists()
                    assert answer["tool_call_id"] == "fresh" and "RECOVERED" in output, answer
    finally:
        server.shutdown()
        server.server_close()


def test_packaged_shell_opens_transferred_ledger_in_both_directions():
    import subprocess
    from pal.plugins.migration import migrate_copy
    from tests.test_private_plugin_state import _legacy, _local_config, _settled, _shell_evidence

    prefix = Path(os.environ["PAL_NATIVE_RELEASE_TEST_PREFIX"])
    site, = prefix.glob("lib/python*/site-packages")
    package = Path(os.environ.get("PAL_TEST_SHELL_PACKAGE", str(site)))
    verify = """
import json, sys
from pathlib import Path
sys.path.insert(0, sys.argv[1])
from pal_shell_native.resident_state import FileCheckpoint
from pal_shell_contracts import load_local_target
owner = Path(sys.argv[2])
target = load_local_target(owner)
assert Path(target.socket_path) == owner / 'data/local-worker/worker.sock'
assert Path(target.client_key).is_file()
store = FileCheckpoint(owner)
value = store.load()
store.validate_transfer(value)
assert value == json.loads(sys.stdin.read())
value['scopes']['one']['revision'] += 1
store.save(value)
"""
    with tempfile.TemporaryDirectory() as directory:
        old, new, back = (Path(directory).resolve() / name for name in ("old", "new", "back"))
        _legacy(old)
        _local_config(old)
        expected = _settled()
        _shell_evidence(old, expected)
        for source, dest, reverse in ((old, new, False), (new, back, True)):
            migrate_copy(source, dest, reverse=reverse)
            owner = dest if reverse else dest / "sidecars/remote"
            subprocess.run([prefix / "bin/python", "-I", "-c", verify, package, owner],
                           input=json.dumps(expected), text=True, check=True, timeout=10)
            expected["scopes"]["one"]["revision"] += 1


@pytest.mark.parametrize("grant", [True, False])
def test_remote_setup_manual_follows_live_authorized_attachment(grant):
    from pal.plugins.layout import roster

    plan = roster({"skill": {}, "remote": {}}, management=True, execution=True)
    assert plan["links"] == [{"consumer": "skill", "provider": "remote", "service": "pal.declared-skills.v1"}]
    if not grant:
        plan["links"].clear()
    read = {"alias": "read_skill", "arguments": {"name": "pal.remote.setup", "include_manual": True}}
    actions = [read]
    if grant:
        for operation in ("detach", "attach", "reload"):
            actions.extend([{"alias": "manage_plugin", "arguments": {"name": "remote", "operation": operation}}, read])
    seen = []

    def shadow(builtins):
        # A stale interpreter wheel must never override the package generation.
        wheel = builtins.parent.parent / "pal_shell_native"
        wheel.mkdir()
        (wheel / "__init__.py").write_text("raise ImportError('unselected interpreter wheel')")

    def declare(directory, _):
        # Conversely the package may not accidentally shadow the SDK itself.
        plugin = directory / "plugins/community/remote"
        plugin.mkdir(parents=True)
        (plugin / "pal.py").write_text("raise ImportError('shadow SDK')")

    def respond(request):
        n = len(seen)
        seen.append(request)
        if n == len(actions):
            return _text_reply("end", "Done.")
        if n in (3, 5):
            # Change only the installed private copy before attach and reload.
            manual = root / "plugins/community/remote/pal_shell_native/remote_setup_manual.py"
            text = manual.read_text().split("\n# fixture edition", 1)[0]
            manual.write_text(text + f'\n# fixture edition\nPAL_REMOTE_SETUP_MANUAL = "edition-{n} " + PAL_REMOTE_SETUP_MANUAL\n')
        return _tool_calls_reply(f"step{n}", [(f"call{n}", "call_tool", actions[n])])

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            with installed_services(root, url, "skill", management=True, shell_execution=True, host_plan=plan,
                                    channel_fixture=declare, package_fixture=shadow):
                frames = _send_socket_turn(root / "pal.sock", "Read the attached manual.")
                assert "Done." in "".join(frame.get("text") or "" for frame in frames), frames
            assert len(seen) == len(actions) + 1
            assert len({_frozen_prefix(request) for request in seen}) == 1
            for index, request in enumerate(seen[1:]):
                message = request["messages"][-1]
                assert message["role"] == "tool"
                body = json.dumps(message["content"], ensure_ascii=False)
                if index % 2:
                    assert "logical_unload_committed" in body, body[:500]
                elif not grant or index == 2:
                    assert "skill_not_found" in body and "Pal Remote Host Setup" not in body, body[:500]
                else:
                    assert "Pal Remote Host Setup" in body and "sidecars/remote" in body, body[:500]
                    if index:
                        assert f"edition-{index - 1}" in body, body[:500]
                    if index == 6:
                        assert "edition-3" not in body
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.parametrize("fault", ["handshake", "obsolete", "descriptor", "manifest", "surface", "catalogue"])
def test_faulted_startup_requires_explicit_detach_before_basic_execution(tmp_path, monkeypatch, fault):
    import shutil
    root = tmp_path / "runtime"
    root.mkdir(mode=0o700)
    site, = Path(os.environ["PAL_NATIVE_RELEASE_TEST_PREFIX"]).glob("lib/python*/site-packages")
    source = Path(os.environ.get("PAL_TEST_SHELL_PACKAGE", str(site)))
    broken = tmp_path / "broken"
    broken.mkdir()
    for entry in ("plugin.toml", "sidecar.json", "pal_shell_native", "pal_shell_remote", "pal_shell_contracts", "backend"):
        (broken / entry).symlink_to((source / entry).resolve())
    started = root / "attempted"
    (broken / "sidecar.py").write_text(f"from pathlib import Path\nPath({str(started)!r}).touch()\nraise SystemExit(1)\n")
    if fault == "descriptor":
        (broken / "sidecar.json").unlink()
        (broken / "sidecar.json").write_text("{")
    elif fault == "manifest":
        # Previous host-approved binding survives an unreadable package.
        (root / "config").mkdir(exist_ok=True)
        (root / "config/.execution-owner").write_text("remote")
        (broken / "plugin.toml").unlink()
        (broken / "plugin.toml").write_text("plugin_id = [")
    elif fault == "surface":
        (broken / "pal_shell_native").unlink()
        shutil.copytree(source / "pal_shell_native", broken / "pal_shell_native")
        (broken / "pal_shell_native/native_direct.json").write_text("[]")
    elif fault == "catalogue":
        previous = json.loads((broken / "sidecar.json").read_text())
        previous["tools"][0]["next_tool_hints"] = ["bad"]
        (broken / "sidecar.json").unlink()
        (broken / "sidecar.json").write_text(json.dumps(previous))
    elif fault == "obsolete":
        previous = json.loads((broken / "sidecar.json").read_text())
        previous.pop("post_events")
        previous["tool_observations"] = True
        previous["execution_surface"] = previous.pop("replaces")["surface"]
        (broken / "sidecar.json").unlink()
        (broken / "sidecar.json").write_text(json.dumps(previous))
    monkeypatch.setenv("PAL_TEST_SHELL_PACKAGE", str(broken))
    marker = root / "must-not-exist"
    seen = []

    def respond(request):
        seen.append(request)
        if len(seen) == 1:
            return _tool_calls_reply("blocked", [("probe", "run_shell", {"cmd": f"touch {marker}"})])
        if len(seen) == 2:
            return _tool_calls_reply("withdraw", [("detach", "call_tool", {
                "alias": "manage_plugin", "arguments": {"name": "remote", "operation": "detach"}})])
        if len(seen) == 3:
            return _tool_calls_reply("resume", [("basic", "run_shell", {"cmd": "printf basic-ready"})])
        return _text_reply("done", "Checked.")

    server, url = _start_model_server(respond)
    try:
        with installed_services(root, url, management=True, shell_execution=True):
            result = _send_socket_turn(root / "pal.sock", "Test a failed handshake.")
            assert "Checked." in str(result), result
        assert started.exists() == (fault == "handshake")
        assert not marker.exists(), "A failed handshake silently selected the basic provider"
        replies = [m["content"] for m in seen[-1]["messages"] if m["role"] == "tool"]
        assert len(replies) == 3 and "provider_unavailable" in str(replies[0]), replies
        assert "basic-ready" in str(replies[2]), replies
        assert len({_frozen_prefix(request) for request in seen}) == 1
    finally:
        server.shutdown()
        server.server_close()
