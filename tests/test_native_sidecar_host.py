"""Installed resident, private socket and a real single-plugin Portal process."""
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time

import pytest

from tests.isolated_demo.developer.test_native_active_tools import (
    _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
)
from tests.native_service_fixture import ServiceDiagnostics, installed_services
from tests.test_native_shell_switch import _frozen_prefix

FIXTURE = Path(__file__).parent / "isolated_demo/developer/sidecar_fixture.py"


def test_sidecar_sdk_matches_portal_and_typing_contract():
    root = Path(__file__).resolve().parents[1]
    subprocess.run([sys.executable, root / "scripts/native/sync_softusb.py", "--check"], check=True)
    index = root / "src/include/pal_native/sidecar.def"
    sources = re.findall(r'^#include "([^"]+)"$', index.read_text(), re.M)
    contract = "".join((index.parent / name).read_text() for name in sources).replace("SOFTUSB_METHOD(", "PAL_SIDECAR(")
    entries = re.findall(r"^PAL_SIDECAR\((\w+), (0x[0-9a-fA-F]+), \d+\)$", contract, re.M)
    methods = {name: int(code, 16) for name, code in entries}
    assert len(set(methods.values())) == len(entries) == len(methods) == contract.count("PAL_SIDECAR(")
    stub = (root / "tests/native_support/contracts/_pal_sidecar.pyi").read_text()
    assert set(re.findall(r"^(\w+): Final\[int\]$", stub, re.M)) == methods.keys()
    functions = sorted(re.findall(r"^def (\w+)\(", stub, re.M))
    if location := os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX"):
        prefix = Path(location).absolute()
        manifest = subprocess.check_output([
            prefix / "bin/python", "-I", "-B", "-c", """
import json, sys
sys.path.insert(0, sys.argv[1])
import _pal_sidecar as api
print(json.dumps([
    {name: value for name, value in vars(api).items() if isinstance(value, int)},
    sorted(name for name, value in vars(api).items() if callable(value) and not name.startswith("_")),
]))
""", prefix / "lib/pal-native",
        ])
        assert json.loads(manifest) == [methods, functions]


def test_sidecar_typed_arguments_and_binary_receipts():
    if prefix := os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX"):
        python = Path(prefix) / "bin/python"
        directory = Path(prefix) / "lib/pal-native"
    elif build := os.environ.get("PAL_NATIVE_MODEL_BUILD"):
        python = Path(sys.executable)
        directory = Path(build)
        if not (directory / "_pal_sidecar.so").exists():
            pytest.skip("requires native sidecar image")
    else:
        pytest.skip("requires native sidecar image")
    subprocess.run([python, "-I", "-B", "-c", r"""
import sys
sys.path.insert(0, sys.argv[1])
import _pal_sidecar as api

channel, serial, payload = 2**64 - 2, 2**63 + 1, b"before\x00after\xff"
packet = api.peer_request(channel, serial, payload)
assert api.unpack(packet) == (api.Peer, channel, serial, payload)
for success in (True, False):
    response = api.respond(api.Peer, channel, serial, success, payload)
    accepted, body = api.peer_receipt(channel, serial, response)
    assert accepted is success and body == payload

def rejected(expected, method, *args):
    try:
        method(*args)
    except expected:
        return
    raise AssertionError(method.__name__)

rejected(TypeError, api.peer_request, channel, serial)
for invalid in ("text", bytearray(payload), memoryview(payload)):
    rejected(TypeError, api.peer_request, channel, serial, invalid)
rejected(ValueError, api.peer_request, channel, serial, b"x" * 1048577)
rejected(ValueError, api.peer_receipt, channel, serial + 1, response)
rejected(ValueError, api.unpack, b"invalid")
""", directory.absolute()], check=True, timeout=15)


def install(root, config, *, source=FIXTURE):
    prefix = Path(os.environ["PAL_NATIVE_RELEASE_TEST_PREFIX"])
    bundle = root / "plugins/community/fixture"
    bundle.mkdir(parents=True)
    (bundle / "plugin.toml").write_text('''plugin_id="fixture"
module_id="fixture"
version="1.0.0"
entrypoint="fixture"
lifecycle_protocol="raii.v1"
enabled_by_default=true
requires_ports=[]
requires_plugins=[]
''')
    script = bundle / "sidecar.py"
    shutil.copyfile(source, script)
    data = subprocess.check_output(
        [prefix / "bin/python", "-B", script, "--describe"], cwd=root,
        env={"PYTHONPATH": str(prefix / "lib/pal-native")},
    )
    (bundle / "sidecar.json").write_bytes(data)
    (root / "config").mkdir(exist_ok=True)
    (root / "config/native_tool_providers.json").write_text(json.dumps({
        "protocol": "pal.sidecar.v1", "providers": {"fixture": config}, "management": True,
    }))


def mapped_without_interpreter(pid):
    proc = Path(f"/proc/{pid}/maps")
    if proc.exists():
        images = proc.read_text()
        assert "libpython" not in images
        assert "pal_native_python_channel" not in images
        assert "_pydantic_core." not in images


@pytest.mark.parametrize("residency", ["resident", "on_demand"])
def test_installed_plugin_attaches_with_frozen_surface_and_no_python(residency):
    seen = []
    actions = [("echo", {"value": "pid"}), ("echo", {"value": "delivery"}), ("echo", {"value": "verify"}),
               ("echo", {"value": 42}), ("echo", {"value": "malformed"}), ("echo", {"value": "verify_abort"}),
               ("manage_plugin", {"name": "fixture", "operation": "reload"}),
               ("echo", {"value": "pid"}), ("echo", {"value": "crash"})]

    def model(request):
        index = len(seen)
        seen.append(request)
        if index == len(actions):
            return _text_reply("end", "Done.")
        name, args = actions[index]
        return _tool_calls_reply(f"step{index}", [(f"call{index}", "call_tool", {"alias": name, "arguments": args})])

    server, url = _start_model_server(model)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            def declare(root, _db):
                install(root, {"residency": residency})

            check = os.environ.get("PAL_USB_MEMCHECK")
            with installed_services(root, url, channel_fixture=declare,
                                    memcheck_dir=Path(check) / residency if check else None) as proc:
                mapped_without_interpreter(proc.pid)
                frames = _send_socket_turn(root / "pal.sock", "Use the fixture.")
                assert "Done." in "".join(frame.get("text") or "" for frame in frames), frames
                mapped_without_interpreter(proc.pid)
            assert len(seen) == len(actions) + 1
            assert len({_frozen_prefix(request) for request in seen}) == 1
            replies = [m["content"] for m in seen[-1]["messages"] if m["role"] == "tool"]
            receipts = [item if isinstance(item, str) else "".join(part["text"] for part in item) for item in replies]
            assert len(receipts) == len(actions), receipts
            assert receipts[0].startswith("child="), receipts
            assert "delivery requested" in receipts[1] and "verify" in receipts[2], receipts
            assert "value" in receipts[3] and "type" in receipts[3], receipts
            assert "Verify" in receipts[4] and "private invalid" not in receipts[4], receipts
            assert "commit,ack,abort" in receipts[5], receipts
            assert json.loads(receipts[6])["status"] == "ok", receipts
            assert re.match(r"child=\d+", receipts[7]) and receipts[0] != receipts[7], receipts
            assert "Verify" in receipts[8], receipts
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.parametrize("scenario", ["file", "long", "shell", "stale", "guard"])
def test_installed_builtin_services(tmp_path, scenario):
    seen = []
    path = tmp_path / "source"
    path.write_text("before\nsecond\n")
    target = {"file_path": str(path)}
    change = ("edit_file", {**target, "edits": [{"old_string": "before", "new_string": "after", "line_hint": 999}]})
    if scenario == "file":
        actions = [change, ("write_file", {**target, "content": "bad"}), ("read_file", target), change, ("read_file", target),
                   ("write_file", {**target, "content": "replaced\n"}), ("read_file", target)]
    elif scenario == "guard":
        path.write_text("before\nsecond\nbefore\n")
        snapshot = tmp_path / "pal/data/result-snapshots/saved.txt"
        actions = [change, ("edit_file", {"file_path": str(snapshot), "edits": change[1]["edits"]}),
                   ("edit_file", {**target, "edits": change[1]["edits"] + [{"old_string": "second", "new_string": "middle"}]})]
    elif scenario == "long":
        path.write_text("a\n" * 800 + "before\n" + "b\n" * 800)
        actions = [("read_file", target), change, ("read_file", {**target, "offset": 801, "limit": 1}), change]
    elif scenario == "stale":
        actions = [("read_file", target), change, ("read_file", target)]
    else:
        actions = [("run_shell", {"cmd": "cat; printf warning >&2", "stdin": "first"}),
                   ("run_shell", {"cmd": "exit 7"}), ("run_shell", {"cmd": "sleep 2", "timeout_ms": 40}),
                   ("run_shell", {"cmd": "printf never", "tty": True}),
                   ("run_shell", {"cmd": "printf never", "sudo": True}),
                   ("run_shell", {"cmd": "printf never", "target": "other"}),
                   ("run_shell", {"cmd": "true"})]

    def model(request):
        index = len(seen)
        seen.append(request)
        if scenario == "guard" and index == 0:
            snapshot.parent.mkdir(parents=True, exist_ok=True)
            snapshot.write_text("before\n")
        if scenario == "stale" and index == 1:
            path.write_text("before\nexternal edit\n")
        if index >= len(actions):
            return _text_reply("end", "Done.")
        name, args = actions[index]
        return _tool_calls_reply(f"step{index}", [(f"call{index}", name, args)])

    server, url = _start_model_server(model)
    try:
        with installed_services(tmp_path / "pal", url, execution=True) as proc:
            mapped_without_interpreter(proc.pid)
            frames = _send_socket_turn(tmp_path / "pal/pal.sock", "Use the local tools.")
            assert "Done." in "".join(frame.get("text") or "" for frame in frames), frames
            mapped_without_interpreter(proc.pid)
        assert len(seen) == len(actions) + 1
        replies = [m["content"] for m in seen[-1]["messages"] if m["role"] == "tool"]
        items = [item if isinstance(item, str) else "".join(part["text"] for part in item) for item in replies]
        assert len(items) == len(actions), items
        if scenario == "file":
            assert items[0] == "Done" and "after" in items[2] and "EDIT_FAILED" in items[3], items
            assert "NOT_READ" in items[1] or "PARTIAL_READ" in items[1], items
            assert items[5] == "Done" and path.read_text() == "replaced\n", items
        if scenario == "guard":
            assert "multiple matches" in items[0] and "around line 999" in items[0], items
            assert "immutable_result_snapshot" in items[1] and snapshot.read_text() == "before\n", items
            assert "multiple matches" in items[2] and "+middle" not in items[2] and '"index":0' in items[2], items
            assert path.read_text() == "before\nmiddle\nbefore\n"
        if scenario == "long":
            assert "snapshot_id" in items[0] and "before" not in items[0]
            assert items[1] == "Done" and "after" in items[2] and "EDIT_FAILED" in items[3], items[1:]
        if scenario == "stale":
            assert items[1] == "Done" and "external edit" in items[2], items
            assert path.read_text() == "after\nexternal edit\n"
        if scenario == "shell":
            assert items[0] == "stdout:\nfirst\nstderr:\nwarning" and "Exit code: 7" in items[1], items
            assert "timed out" in items[2] and all("never" not in item for item in items[3:6]), items
            assert items[-1] == "Done", items
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.parametrize("sandbox,authorize,idle", [
    ("off", True, False), ("platform", True, False), ("off", False, False),
    ("off", True, True), ("platform", True, True),
])
def test_link_grant_roundtrip_revoke_and_replace(sandbox, authorize, idle):
    if sandbox == "platform" and not shutil.which("bwrap"):
        pytest.skip("requires local Linux bwrap")
    names = ["consumer", "supplier"]
    seen = []
    actions = [("probe", {})]
    if idle:
        actions += [("end", {}), ("probe", {})]
    elif authorize:
        actions += [("manage_plugin", {"name": "supplier", "operation": "detach"}),
                    ("probe", {}), ("manage_plugin", {"name": "supplier", "operation": "attach"}),
                    ("probe", {})]

    def declare(root, _db):
        prefix = Path(os.environ["PAL_NATIVE_RELEASE_TEST_PREFIX"])
        install(root, {})
        template = root / "plugins/community/fixture"
        for name in names:
            p = template.with_name(name)
            p.mkdir()
            (p / "plugin.toml").write_text((template / "plugin.toml").read_text().replace("fixture", name))
            shutil.copyfile(FIXTURE.with_name("peer_fixture.py"), p / "sidecar.py")
            (p / "identity").write_text(name)
            (p / "sidecar.json").write_bytes(subprocess.check_output(
                [prefix / "bin/python", "-B", p / "sidecar.py", "--describe"],
                cwd=root, env={"PYTHONPATH": str(prefix / "lib/pal-native")}))
        shutil.rmtree(template)
        grants = [{"consumer": "consumer", "provider": "supplier", "service": "echo.v1"}]
        policies = {name: {"sandbox": sandbox, "residency": "on_demand"} for name in names}
        if idle:
            policies["consumer"]["residency"] = "resident"
            policies["supplier"]["idle_timeout_seconds"] = 1
        (root / "config/native_tool_providers.json").write_text(json.dumps({
            "protocol": "pal.sidecar.v1", "management": True,
            "providers": policies,
            "links": grants if authorize else [],
        }))

    def model(request):
        index = len(seen)
        seen.append(request)
        if index >= len(actions):
            return _text_reply("done", "Done.")
        if idle and index == 1:
            return _text_reply("between", "Done.")
        name, args = actions[index]
        return _tool_calls_reply(f"step{index}", [(f"call{index}", "call_tool", {"alias": name, "arguments": args})])

    server, url = _start_model_server(model)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            with installed_services(root, url, channel_fixture=declare) as proc:
                frames = _send_socket_turn(root / "pal.sock", "Exercise the direct service.")
                assert "Done." in str(frames), frames
                if idle:
                    import time
                    deadline = time.monotonic() + 6
                    retired = root / "sidecars/supplier/closed"
                    while not retired.is_file() and time.monotonic() < deadline:
                        time.sleep(0.04)
                    assert retired.is_file(), "unused grant kept on-demand plugin resident"
                    frames = _send_socket_turn(root / "pal.sock", "Use that service again.", "next-turn")
                    assert "Done." in str(frames), frames
                mapped_without_interpreter(proc.pid)
            assert len(seen) == len(actions) + 1
            text = str([m["content"] for m in seen[-1]["messages"] if m["role"] == "tool"])
            if idle:
                assert "no-grant" not in text and len((root / "sidecars/supplier/closed").read_text().splitlines()) == 2
            else:
                assert "no-grant" in text, text
            found = re.findall(r"received=2150656,link=(\d+),pid=(\d+)", text)
            if authorize:
                assert len(found) == 2, text
                assert found[0][0] != found[1][0] and found[0][1] == found[1][1], text
            else:
                assert not found, text
            assert len({_frozen_prefix(request) for request in seen}) == 1
    finally:
        server.shutdown()
        server.server_close()


def test_builtin_manual_sidecar_examples_are_runnable():
    from pal.skill.builtin_skills import PAL_CHANNEL_PROVIDER_DEVELOPMENT_MANUAL, PAL_PLUGIN_DEVELOPMENT_MANUAL

    location = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if not location:
        pytest.skip("requires a candidate installation")
    prefix = Path(location).absolute()
    plugin = PAL_PLUGIN_DEVELOPMENT_MANUAL.split("## Native tool provider", 1)[1]
    channel = PAL_CHANNEL_PROVIDER_DEVELOPMENT_MANUAL.split("## Native physical provider", 1)[1]

    def code(manual, language):
        return manual.split("```" + language + "\n", 1)[1].split("```", 1)[0]

    def describe(path, state):
        return subprocess.check_output(
            [prefix / "bin/python", "-B", path, "--describe"], cwd=path.parent,
            env={"PYTHONPATH": str(prefix / "lib/pal-native"), "PAL_PLUGIN_STATE": str(state)}, timeout=15)

    def install_manual(root, _db):
        bundle = root / "plugins/community/demo"
        bundle.mkdir(parents=True)
        (bundle / "plugin.toml").write_text(code(plugin, "toml"))
        script = bundle / "sidecar.py"
        script.write_text(code(plugin, "python"))
        with tempfile.TemporaryDirectory(dir=root) as temporary:
            state = Path(temporary)
            contract = describe(script, state)
            assert contract == describe(script, state)
            (bundle / "sidecar.json").write_bytes(contract)
            host = state / "channel_host.py"
            host.write_text(code(channel, "python"))
            assert json.loads(describe(host, state)) == json.loads(code(channel, "json"))
        (root / "config").mkdir(exist_ok=True)
        (root / "config/native_tool_providers.json").write_text(code(plugin, "json"))

    rows = []
    requests = [
        ("demo_status", {"section": "version"}),
        ("demo_status", {"section": "incorrect"}),
        ("demo_status", {"section": "version", "unexpected": True}),
        ("manage_plugin", {"name": "demo", "operation": "reload"}),
        ("demo_status", {"section": "version"}),
    ]

    def model(request):
        index = len(rows)
        rows.append(request)
        if index == len(requests):
            return _text_reply("manual-done", "Checked.")
        alias, arguments = requests[index]
        return _tool_calls_reply(f"manual-{index}", [
            (f"example-{index}", "call_tool", {"alias": alias, "arguments": arguments}),
        ])

    server, url = _start_model_server(model)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            with installed_services(root, url, channel_fixture=install_manual) as proc:
                frames = _send_socket_turn(root / "pal.sock", "Check the manual.")
                assert "Checked." in str(frames), frames
                mapped_without_interpreter(proc.pid)
        assert len(rows) == len(requests) + 1
        assert len({_frozen_prefix(row) for row in rows}) == 1
        for index, text in enumerate(("Demo version 1.", "Use section=version.", "unexpected",
                                      '"logical_unload_committed":true', "Demo version 1.")):
            msg, = [m for m in rows[index+1]["messages"] if m.get("tool_call_id") == f"example-{index}"]
            assert text in str(msg["content"]), msg
    finally:
        server.shutdown()
        server.server_close()


def test_schema_receipts_are_local_to_one_invocation(tmp_path):
    """Invalid input and a broken validator must never dispatch or lose sibling requests."""
    source = tmp_path / "schema_probe.py"
    source.write_text('''from pal.plugins.sidecar import Plugin, Result
import os

service = Plugin("fixture")

@service.tool(is_parallel_safe=False, alias="read_demo", canonical="fixture.read_demo", description="Read a marker.",
              use_when="Testing input", do_not_use_when="Mutating state",
              input_schema={"type": "object", "properties": {
                 "row": {"type": "object", "required": ["title"],
                    "properties": {"title": {"type": "string"}, "broken": {"$ref": "#/$defs/noSuchEntry"}},
                    "additionalProperties": False}}, "required": ["row"], "additionalProperties": False})
async def read_demo(args):
    if args["row"] != {"title": "ok"}:
        raise ValueError("unvalidated dispatch")
    return Result("healthy-" + str(os.getpid()), "none")

service.run()
''')
    seen = []
    inputs = [{"title": "ok"}, {}, {"title": 77}, {"title": "ok", "extra": "SECRET-v42"},
              {"title": "ok", "broken": "SECRET-ref"}, {"title": "ok"}]

    def model(req):
        n = len(seen)
        seen.append(req)
        if n == len(inputs):
            return _text_reply("schema-end", "Done.")
        return _tool_calls_reply(f"row-{n}", [(f"probe-{n}", "call_tool", {
            "alias": "read_demo", "arguments": {"row": inputs[n]},
        })])

    server, url = _start_model_server(model)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            def declare(root, _db):
                install(root, {"residency": "resident"}, source=source)

            with installed_services(root, url, channel_fixture=declare):
                frames = _send_socket_turn(root / "pal.sock", "Check input failures.")
                assert "Done." in str(frames), frames
        assert len(seen) == len(inputs) + 1
        replies = ["".join(p["text"] for p in msg["content"]) for msg in seen[-1]["messages"] if msg["role"] == "tool"]
        assert len(replies) == len(inputs)
        assert replies[0].startswith("healthy-") and replies[0] == replies[-1]
        for index, field, rule in ((1, "title", "required"), (2, "title", "type string"), (3, "extra", "additionalProperties")):
            assert f"$.row.{field}" in replies[index] and rule in replies[index]
            assert "Correct the indicated fields" in replies[index] and "did not start" in replies[index] and "man_tool" in replies[index]
        assert "plugin_schema_unavailable" in replies[4] and "did not start" in replies[4]
        assert "Correct the indicated fields" not in replies[4] and "reload" in replies[4]
        assert "SECRET-" not in str(replies)
    finally:
        server.shutdown()
        server.server_close()


def test_parallel_refill_order_and_exclusive_generation(tmp_path):
    # The first call can finish only after the fifth has started. A serial
    # dispatcher or a fixed group of four fails this probe deterministically.
    script = tmp_path / "window.py"
    script.write_text(FIXTURE.read_text().replace("is_parallel_safe=False", "is_parallel_safe=True")
                      .replace("await release.wait()", "await asyncio.wait_for(release.wait(), 3)"))
    steps = [("echo", {"value": v}) for v in ("first", "pid", "a", "b", "second")]
    steps += [("rescan_plugins", {}), ("echo", {"value": "verify"}),
              ("manage_plugin", {"name": "fixture", "operation": "reload"}),
              ("echo", {"value": "pid"}), ("echo", {"value": "new"}),
              ("rescan_plugins", {}), ("list_plugins", {}), ("inspect_plugin", {"name": "fixture"}),
              ("manage_channel_endpoint", {"name": "missing", "operation": "restart"})]
    seen = []

    def model(request):
        seen.append(request)
        if len(seen) > 1:
            return _text_reply("end", "Done.")
        return _tool_calls_reply("window", [
            (f"job{i}", "call_tool", {"name": name, "args": args} if i % 2 else {"alias": name, "arguments": args})
            for i, (name, args) in enumerate(steps)
        ])

    server, url = _start_model_server(model)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            def declare(root, _db):
                install(root, {"residency": "resident"}, source=script)
            with installed_services(root, url, channel_fixture=declare):
                frames = _send_socket_turn(root / "pal.sock", "Run all checks.")
                assert "Done." in str(frames), frames
        assert len(seen) == 2 and seen[0]["tools"] == seen[1]["tools"]
        results = [m for m in seen[1]["messages"] if m["role"] == "tool"]
        assert [m["tool_call_id"] for m in results] == [f"job{i}" for i in range(len(steps))]
        text = ["".join(p["text"] for p in m["content"]) for m in results]
        assert text[0].startswith("first") and text[4].startswith("second"), text
        assert "scan_errors" in text[5] and text[6].startswith("verify"), text
        assert text[1].startswith("child=") and text[8].startswith("child=") and text[1] != text[8]
        assert '"status":"ok"' in text[7] and "scan_errors" in text[10], text
        assert "fixture" in text[11] and "fixture" in text[12]
        assert "channel_not_found" in text[13], text
    finally:
        server.shutdown()
        server.server_close()


def test_parallel_commit_refusal_drains_each_pending_delivery_once(tmp_path):
    audit = tmp_path / "delivery.log"
    script = tmp_path / "refusal.py"
    source = FIXTURE.read_text().replace("is_parallel_safe=False", "is_parallel_safe=True")
    start = source.index("    if args", source.index("async def echo("))
    script.write_text(source[:start] + f'''
    name = args["value"]
    def record(action):
        with open({str(audit)!r}, "a") as log:
            print(action, name, file=log)
    async def commit():
        record("commit")
        if name == "first":
            raise RuntimeError("reject commit")
    async def abort():
        record("abort")
        if name == "second":
            raise RuntimeError("reject cleanup")
    async def ack():
        record("ack")
    record("invoke")
    return Result(name, "none", Delivery(commit, abort, ack))

service.run()
''')
    names = ("first", "second", "third")
    seen = []

    def model(request):
        seen.append(request)
        if len(seen) > 1:
            return _text_reply("unexpected", "Unexpected retry.")
        return _tool_calls_reply("refusal", [
            (name, "call_tool", {"name": "echo", "args": {"value": name}}) for name in names
        ])

    server, url = _start_model_server(model)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)

            def declare(root, _db):
                install(root, {"residency": "resident"}, source=script)

            # Cleanup itself failed. A clean close here would hide an unresolved transport effect.
            with installed_services(root, url, channel_fixture=declare,
                                    expected_unresolved_effects=[{"kind": 7, "extent": "uncertain"}]) as proc:
                frames = _send_socket_turn(root / "pal.sock", "Check delivery refusal.")
                assert proc.poll() is None
        lines = audit.read_text().splitlines()
        assert sorted(lines[:3]) == sorted("invoke " + name for name in names), lines
        assert lines[3:] == ["commit first", "abort first", "abort second", "abort third"], lines
        assert len(seen) == 1, frames
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.parametrize(("terminal", "value", "effects"), [
    ("ack", "delivery", "commit,ack"), ("abort", "malformed", "abort"),
])
def test_late_terminal_reply_releases_only_its_attachment(terminal, value, effects):
    """Expire a real terminal RPC. No replay, delayed confirmation or stuck reload."""
    requests = []
    pending = []
    live = ServiceDiagnostics()

    def model(request):
        requests.append(request)
        index = len(requests)
        if pending:
            name, args = pending.pop()
            return _tool_calls_reply(f"step{index}", [(f"call{index}", "call_tool", {"alias": name, "arguments": args})])
        return _text_reply(f"done{index}", "Done.")

    def fixture(root, _db):
        probe = root / "late.py"
        original = f'    actions.append("{terminal}")'
        text = FIXTURE.read_text()
        assert text.count(original) == 1
        probe.write_text(text.replace(original, '    await asyncio.sleep(5.5)\n' + original +
                                     '\n    print("late terminal completed", file=sys.stderr, flush=True)'))
        install(root, {"residency": "resident"}, source=probe)

    server, url = _start_model_server(model)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as tmp:
            root = Path(tmp)
            with installed_services(root, url, channel_fixture=fixture, live_diagnostics=live):
                pending.append(("echo", {"value": value}))
                frames = _send_socket_turn(root / "pal.sock", "first", "first")
                assert not pending
                if terminal == "ack":
                    assert frames[-1]["finish_reason"] == "interrupted"
                else:
                    assert "plugin_abort_unconfirmed" in str(requests[-1])
                live.wait("late terminal completed", deadline=time.monotonic() + 10)
                for name, args in [("echo", {"value": "verify_abort"}),
                                   ("manage_plugin", {"name": "fixture", "operation": "reload"})]:
                    pending.append((name, args))
                    _send_socket_turn(root / "pal.sock", name, name)
                    assert not pending
                    result = [m["content"] for m in requests[-1]["messages"] if m["role"] == "tool"][-1]
                    text = result if isinstance(result, str) else "".join(part["text"] for part in result)
                    if name == "echo":
                        assert text == effects
                    else:
                        assert json.loads(text)["status"] == "ok", text
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.parametrize("payload", [b"3", b"{}", b"null", b"{"])
def test_task_device_failure_is_local_and_recovery_can_be_stopped(payload):
    """A declared failure is valid. A malformed payload retires only that device."""
    live = ServiceDiagnostics()
    diagnostics = []
    with tempfile.TemporaryDirectory(dir="/tmp") as tmp:
        root = Path(tmp)
        marker = root / "fault_sent"

        def fixture(directory):
            path = directory / "skill" / "sidecar.py"
            text = path.read_text()
            assert text.count("    return plugin\n") == 1
            path.write_text(text.replace("    return plugin\n", f"""
    import asyncio, sys, time
    marker = Path({str(marker)!r})
    if marker.exists():
        print("recovery handshake started", file=sys.stderr, flush=True)
        time.sleep(20)
    async def inject():
        await asyncio.sleep(.25)
        marker.touch()
        await plugin.peers.post_event({payload!r})
    plugin.event_port.started = lambda: asyncio.create_task(inject())
    return plugin
"""))

        with installed_services(root, "http://127.0.0.1:1", "skill", package_fixture=fixture, diagnostics=diagnostics,
                                live_diagnostics=live) as proc:
            live.wait("plugin task event unconfirmed", deadline=time.monotonic() + 10)
            if payload != b"3":
                live.wait("recovery handshake started", deadline=time.monotonic() + 10)
            assert proc.poll() is None
            assert _send_socket_turn(root / "pal.sock", "/status")[-1]["type"] == "done"
        assert ("invalid event response" in "".join(diagnostics)) == (payload != b"3")


def test_two_devices_settle_identical_private_claims_independently():
    """Both devices own 'first'. A settlement must go to the issuing attachment."""
    with tempfile.TemporaryDirectory(dir="/tmp") as tmp:
        root = Path(tmp)
        names = ("producer_one", "producer_two")

        def fixture(directory):
            for name in names:
                here = directory / name
                here.mkdir()
                manifest = (directory / "skill/plugin.toml").read_text().replace("skill", name)
                (here / "plugin.toml").write_text(manifest)
                declaration = {"protocol": "pal.sidecar.v1", "provider": name, "tools": [],
                               "post_events": "notice.v1", "continuous": True}
                (here / "sidecar.json").write_text(json.dumps(declaration))
                (here / "sidecar.py").write_text(f"""
import asyncio, json
from pathlib import Path
from pal.plugins.sidecar import Plugin, rpc
class Producer(Plugin):
    def describe(self):
        return json.dumps({declaration!r}, separators=(",", ":")).encode()
    async def publish(self):
        body = ["first", self.name, self.name, "missing", "socket", "missing", self.name]
        assert await self.peers.post_event(json.dumps(body).encode())
    async def operate(self, method, body):
        if method == rpc.Configure:
            if json.loads(body)["op"] == "withdraw_events":
                return b"withdrawn"
            asyncio.get_running_loop().call_later(.25, lambda: asyncio.create_task(self.publish()))
            return b""
        if method == rpc.Task:
            with (Path({str(root)!r}) / self.name).open("a") as out:
                print(body.decode(), file=out)
            return b"1"
        return await super().operate(method, body)
Producer({name!r}).run()
""")

        with installed_services(root, "http://127.0.0.1:1", *names, package_fixture=fixture) as proc:
            deadline = time.monotonic() + 10
            while time.monotonic() < deadline and not all((root / name).exists() for name in names):
                assert proc.poll() is None
                time.sleep(.05)
            assert _send_socket_turn(root / "pal.sock", "/status")[-1]["type"] == "done"
        for name in names:
            assert [json.loads(line) for line in (root / name).read_text().splitlines()] == [
                {"op": "settle", "claim": "first", "disposition": 2}
            ]


@pytest.mark.parametrize("refusal", [None, b"malformed"])
def test_deadline_failure_does_not_suppress_an_independent_device(refusal):
    with tempfile.TemporaryDirectory(dir="/tmp") as directory:
        root = Path(directory)
        names = ("alarm_a", "alarm_b", "clock_source")
        plan = {"protocol": "pal.sidecar.v1", "providers": {name: {} for name in names},
                "links": [{"consumer": name, "provider": "clock_source", "service": "clock.v1"}
                          for name in names[:2]]}

        def fixture(packages):
            for name in names:
                package = packages / name
                package.mkdir()
                (package / "plugin.toml").write_text(
                    (packages / "skill/plugin.toml").read_text().replace("skill", name))
                contract = {"protocol": "pal.sidecar.v1", "provider": name, "tools": [], "continuous": True}
                if name == "clock_source":
                    contract["provides"] = ["clock.v1"]
                else:
                    contract.update(consumes=["clock.v1"], deadline=[], deadline_peer="clock.v1")
                (package / "sidecar.json").write_text(json.dumps(contract))
                (package / "sidecar.py").write_text(f"""
import json
from pathlib import Path
from pal.plugins.sidecar import Plugin, rpc
class Alarm(Plugin):
    def describe(self):
        return json.dumps({contract!r}).encode()
    async def operate(self, method, body):
        if method == rpc.Configure:
            return b""
        if method == rpc.Deadline:
            (Path({directory!r}) / self.name).touch()
            return {refusal!r} if self.name == "alarm_a" else b"1500"
        return await super().operate(method, body)
alarm = Alarm({name!r})
async def time_source(caller, data):
    return b""
if alarm.name == "clock_source":
    alarm.peers.services["clock.v1"] = time_source
else:
    alarm.peers.required.add("clock.v1")
alarm.run()
""")
        with installed_services(root, "http://127.0.0.1:1", *names, package_fixture=fixture, host_plan=plan) as proc:
            deadline = time.monotonic() + 8
            while time.monotonic() < deadline and not (root / "alarm_b").is_file():
                assert proc.poll() is None
                time.sleep(.05)
            assert (root / "alarm_a").exists()
            assert (root / "alarm_b").exists()
            assert _send_socket_turn(root / "pal.sock", "/status")[-1]["type"] == "done"


def test_hot_detach_with_an_event_crossing_the_idle_probe():
    """An event-only device needs the probe and a final disposition before Drain."""
    requests = []

    def model(request):
        requests.append(request)
        if len(requests) == 1:
            return _tool_calls_reply("detach", [("call1", "call_tool", {
                "alias": "manage_plugin", "arguments": {"name": "edge", "operation": "detach"}})])
        return _text_reply("done", "Done.")

    server, url = _start_model_server(model)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as tmp:
            root = Path(tmp)
            log = root / "events"

            def fixture(directory):
                here = directory / "edge"
                here.mkdir()
                manifest = (directory / "skill/plugin.toml").read_text().replace("skill", "edge")
                (here / "plugin.toml").write_text(manifest)
                declaration = {"protocol": "pal.sidecar.v1", "provider": "edge", "tools": [],
                               "post_events": "notice.v1", "continuous": True}
                (here / "sidecar.json").write_text(json.dumps(declaration))
                (here / "sidecar.py").write_text(f"""
import asyncio, json
from pathlib import Path
from pal.plugins.sidecar import Plugin, rpc

def record(value):
    with Path({str(log)!r}).open("a") as out:
        print(json.dumps(value), file=out)

class Producer(Plugin):
    def describe(self):
        return json.dumps({declaration!r}, separators=(",", ":")).encode()

    async def post(self):
        packet = ["one", "edge", "edge", "missing", "socket", "missing", "message"]
        record(await self.peers.post_event(json.dumps(packet).encode()))

    async def probe_idle(self):
        record("probe")
        self.offer = asyncio.create_task(self.post())
        return True

    async def operate(self, method, body):
        if method in (rpc.Configure, rpc.Task):
            msg = json.loads(body)
            if msg["op"] == "withdraw_events":
                await self.offer
                record(msg)
                return b"withdrawn"
            if method == rpc.Task:
                record(msg)
                return b"1"
            return b""
        return await super().operate(method, body)

    async def close(self):
        record("closed")

Producer("edge").run()
""")

            with installed_services(root, url, "edge", package_fixture=fixture, management=True):
                _send_socket_turn(root / "pal.sock", "Detach.")
            assert len(requests) == 2
            raw = requests[-1]["messages"][-1]["content"]
            text = raw if isinstance(raw, str) else "".join(part["text"] for part in raw)
            receipt, _ = json.JSONDecoder().raw_decode(text)
            assert receipt["status"] == "ok" and not receipt["attached"]
            events = [json.loads(line) for line in log.read_text().splitlines()]
            assert events[0] == "probe" and events[-1] == "closed"
            assert events[-2]["op"] == "withdraw_events"
            admitted, = [event for event in events if type(event) is bool]
            settlements = [event for event in events if isinstance(event, dict) and "claim" in event]
            if admitted:
                outcome, = settlements
                assert outcome["claim"] == "one" and outcome["disposition"] in (2, 3)
            else:
                assert not settlements
    finally:
        server.shutdown()
        server.server_close()
