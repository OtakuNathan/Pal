"""Installed, offline acceptance of optional sibling packages. No live device access."""
from __future__ import annotations

import json
import os
from pathlib import Path
import re
import shutil
import subprocess
from tempfile import TemporaryDirectory
from uuid import uuid4

import pytest

from pal.plugins.layout import FIRST_PARTY, roster
from tests.native_service_fixture import installed_services
from tests.test_native_sidecar_host import mapped_without_interpreter
from tests.isolated_demo.developer.test_native_active_tools import (
    _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
)


@pytest.fixture
def sources():
    location = os.environ.get("PAL_TEST_PLUGIN_SOURCES")
    if not location:
        pytest.skip("offline companion checkout collection not supplied")
    return Path(location).resolve(strict=True)


def install_daily_archives(prefix, root, archives):
    """Use the public offline installer and verify what was actually staged."""
    expected = {
        "plugin": {"remote", "android_browser", "oled_status", "st7789_face"},
        "provider": {"android_companion", "voice_intercom"},
    }
    files = [Path(item).resolve(strict=True) for item in archives.split(os.pathsep)]
    result = subprocess.run(
        [prefix / "bin/pal", "package", "install", "--runtime-root", root, *files],
        capture_output=True, check=True, text=True, timeout=60,
        env={"PATH": os.environ.get("PATH", os.defpath), "HOME": str(root), "PYTHONDONTWRITEBYTECODE": "1"},
    )
    *lines, guidance = result.stdout.splitlines()
    assert guidance.startswith("Prepared packages are installed.") and "activate" in guidance
    receipts = [json.loads(line) for line in lines]
    assert len(receipts) == len(files) == sum(map(len, expected.values()))
    for receipt in receipts:
        name, kind = receipt["id"], receipt["kind"]
        expected[kind].remove(name)
        assert receipt["stage"] == "complete" and receipt["status"] == "ready"
        assert receipt["activation"] == "pending_rescan" and receipt["verify_result"]["ok"] is True
        if name == "remote":
            assert receipt["verify_result"]["local_protocol"] == 1
            assert receipt["verify_result"]["remote_protocol"] == 3
        folder = root / ("plugins/community" if kind == "plugin" else "channel/providers") / name
        meta = json.loads((folder / ".pal-package.json").read_text())
        assert all(meta[key] == receipt[key] for key in ("id", "kind", "version", "sha256"))
        assert json.loads((folder / "sidecar.json").read_text())["provider"] == name


def install_package(source, dest, kind):
    if (dest / ".pal-package.json").is_file():
        metadata = json.loads((dest / ".pal-package.json").read_text())
        assert (metadata["kind"], metadata["id"]) == (kind, dest.name)
        return
    from pal.packages.archive import build, unpack

    with TemporaryDirectory(dir="/tmp") as temporary:
        output = Path(temporary)
        package = unpack(build(source, output), output / "unpacked")
        assert (package.kind, package.package_id) == (kind, dest.name)
        shutil.copytree(package.root / "host", dest)
        assert json.loads((dest / "sidecar.json").read_text())["provider"] == dest.name


def mount(root, db, name, source, endpoint, binding, *, port=0):
    dest = root / "channel/providers" / name
    if name in {"android_companion", "voice_intercom"}:
        install_package(source, dest, "provider")
    else:
        dest.mkdir(parents=True)
        for file in source.iterdir():
            if file.suffix in {".toml", ".json", ".py"} and not file.name.startswith("test_"):
                shutil.copyfile(file, dest / file.name)
    db.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
               (endpoint, name, binding, 1, None, None, 0, 1, 0, 0, 0,
                json.dumps({"bind_host": "127.0.0.1", "bind_port": port}), "{}", "created", "original", None))
    return dest


def private(root, name):
    path = root / "sidecars" / ("channel." + name)
    path.parent.mkdir(mode=0o700, exist_ok=True)
    path.mkdir(mode=0o700, exist_ok=True)
    return path


def phone(root, db, sources, identity):
    name = "android_companion"
    folder = mount(root, db, name, sources / "pal-android/pal_plugin/android_companion/android_companion",
                   "phone", "phone:" + identity)
    entry = folder / "channel_host.py"
    entry.write_text("import os\nos.environ['PATH'] = os.environ['PAL_PLUGIN_STATE']\n" + entry.read_text())


def phone_state(stores, identity):
    state = private(stores.parent, "android_companion")
    data = state / "data/channel/phone"
    data.mkdir(parents=True)
    (data / "device").write_text(identity)
    (data / "token").write_text("a" * 40)
    # No real tailnet or paired device is consulted.
    stub = state / "tailscale"
    status = {"BackendState": "Running", "CurrentTailnet": {"MagicDNSEnabled": True},
              "Self": {"DNSName": "fixture.example.ts.net."}}
    peer = {"Node": {"Name": "device.example.ts.net.", "StableID": "fixture-id"}}
    stub.write_text('#!/bin/sh\ncase "$1" in\n'
                    f"status) echo '{json.dumps(status)}' ;;\n"
                    f"whois) echo '{json.dumps(peer)}' ;;\n"
                    "*) exit 1 ;;\nesac\n")
    stub.chmod(0o700)
    return state


@pytest.mark.parametrize("authorized", [True, False])
def test_installed_mobile_control_through_granted_channel(sources, authorized):
    identity = str(uuid4())
    plan = roster({"android_pairing": {}})
    if not authorized:
        plan["providers"]["android_pairing"].clear()
    with TemporaryDirectory(dir="/tmp") as directory:
        root = Path(directory)
        with installed_services(root, "http://127.0.0.1:1", "android_pairing", host_plan=plan,
                                channel_fixture=lambda r, db: phone(r, db, sources, identity),
                                state_fixture=lambda stores: phone_state(stores, identity)) as proc:
            mapped_without_interpreter(proc.pid)
            frames = _send_socket_turn(root / "pal.sock", "/android_pair", "pair")
            message = "".join(item.get("text") or "" for item in frames)
            if authorized:
                assert "fixture.example.ts.net" in message and re.search(r"配对码：\d{8}", message), frames
            else:
                assert "未收到配对回执" in message and "配对码：" not in message
            assert not (root / "sidecars/channel.android_companion/pal.sqlite3").exists()
            assert not (root / "sidecars/android_pairing/data/channel").exists()


def test_installed_pair_and_reconnect_after_channel_reload(sources):
    """A second phone keeps its route and token across the provider process boundary."""
    from websockets.sync.client import connect

    primary, device = str(uuid4()), str(uuid4())
    seen = []

    def respond(req):
        seen.append(req)
        if len(seen) == 1:
            return _tool_calls_reply("reload", [("switch", "call_tool", {
                "alias": "manage_plugin", "arguments": {"name": "android_companion", "operation": "reload"},
            })])
        return _text_reply("done", "Reload checked.")

    def pairing(generation):
        frames = _send_socket_turn(root / "pal.sock", "/android_pair", f"pair-{generation}")
        text = "".join(item.get("text") or "" for item in frames)
        host = re.search(r"fixture\.example\.ts\.net:(\d+)", text)
        digits = re.search(r"配对码：(\d{8})", text)
        assert host and digits
        return "ws://127.0.0.1:" + host[1], digits[1]

    def verify(url, channel):
        auth = {"Authorization": "Bearer " + channel["channel_token"]}
        with connect(url + channel["channel_path"], additional_headers=auth, proxy=None) as ws:
            ws.send(json.dumps(dict(v=1, type="hello", device_id=device)))
            assert json.loads(ws.recv(timeout=8))["type"] == "history"
            ws.send(json.dumps(dict(v=1, type="input", source="text", input_id=str(uuid4()), text="/status")))
            queued = json.loads(ws.recv(timeout=8))
            assert queued["type"] == "queued"
            response = json.loads(ws.recv(timeout=8))
            assert response["type"] == "reply" and response["request_id"] == queued["request_id"], response
            assert "offline" in response["text"], response

    server, url = _start_model_server(respond)
    try:
        with TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            with installed_services(root, url, "android_pairing", management=True,
                                    host_plan=roster({"android_pairing": {}}, management=True),
                                    channel_fixture=lambda r, db: phone(r, db, sources, primary),
                                    state_fixture=lambda stores: phone_state(stores, primary)) as proc:
                address, digits = pairing(0)
                with connect(address + "/v1/pair", proxy=None) as ws:
                    ws.send(json.dumps(dict(v=1, type="pair", device_id=device, name="Second phone",
                                            code=digits, rpc_token="f" * 64)))
                    channel = json.loads(ws.recv(timeout=8))
                    assert channel["type"] == "paired" and channel["phone_host"] == "device.example.ts.net"
                verify(address, channel)
                assert not seen
                frames = _send_socket_turn(root / "pal.sock", "Reload the phone provider.", "reload")
                assert "Reload checked." in str(frames) and len(seen) == 2
                result = next(m for m in seen[1]["messages"] if m.get("tool_call_id") == "switch")
                receipt = str(result["content"])
                assert '"status":"ok"' in receipt and '"logical_unload_committed":true' in receipt, result
                verify(pairing(1)[0], channel)
                assert len(seen) == 2
                mapped_without_interpreter(proc.pid)
    finally:
        server.shutdown()
        server.server_close()


def test_installed_avatar_emotion_receipt(sources):
    def install(root, db):
        source = sources / "desktop_avatar"
        mount(root, db, "desktop_avatar", source / "server", "avatar", "desktop")
        shutil.copytree(source / "plugin", root / "plugins/community/desktop_avatar_emotion",
                        ignore=shutil.ignore_patterns("__pycache__"))

    seen = []
    def respond(request):
        seen.append(request)
        if len(seen) == 1:
            return _tool_calls_reply("emotion", [("pose", "show_emotion", {"emotion": "happy"})])
        return _text_reply("done", "Done.")

    server, url = _start_model_server(respond)
    try:
        with TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            plan = roster({"emotion": {}, "desktop_avatar_emotion": {}})
            with installed_services(root, url, "emotion", host_plan=plan, channel_fixture=install) as proc:
                mapped_without_interpreter(proc.pid)
                frames = _send_socket_turn(root / "pal.sock", "Render locally.")
                assert "Done." in str(frames)
                result = str([entry["content"] for entry in seen[1]["messages"] if entry["role"] == "tool"])
                assert "desktop_avatar:avatar" in result and "accepted" in result, result
    finally:
        server.shutdown()
        server.server_close()


def test_installed_android_browser_uses_paired_transport_and_artifact(sources):
    import base64
    import hashlib
    import io
    from PIL import Image

    identifier, session = str(uuid4()), str(uuid4())
    png = io.BytesIO()
    Image.new("RGB", (60, 80), "blue").save(png, "PNG")
    payload = png.getvalue()
    secret = uuid4().hex
    descriptor = {"v": 1, "id": identifier, "session": session, "name": "Loopback", "model": "Mock", "sdk": 35,
                  "ready": {"accessibility": True, "workspace": True, "human_owned": False}}
    picture = {"surface": {"epoch": 1, "width": 120, "height": 160}, "frame_age_ms": 0,
               "app": {"package": "local.test", "activity": "Stub"},
               "image": {"mime": "image/png", "width": 60, "height": 80, "sha256": hashlib.sha256(payload).hexdigest(),
                         "base64": base64.b64encode(payload).decode()}}
    def install(root, db):
        phone(root, db, sources, identifier)
        install_package(sources / "pal-android/pal_plugin/android_browser", root / "plugins/community/android_browser", "plugin")
        module = root / "channel/providers/android_companion/browser_port.py"
        # Replace only the physical HTTP call. The native contract, browser
        # codec, scoped peer channels and screenshot registration stay real.
        with module.open("a") as stream:
            stream.write(f"""
def exchange(phone, operation, body):
    if operation == 'describe':
        return json.dumps({descriptor!r}).encode()
    request = json.loads(body)
    assert request['session'] == {session!r}
    assert request['operation']['kind'] == 'screenshot'
    return json.dumps({{'v': 1, 'id': request['id'], 'kind': 'completed', 'value': {picture!r}}}).encode()
""")

    def state(stores):
        phone_state(stores, identifier)
        path = stores / "channel.android_companion/data/android_companion/devices.json"
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps({"v": 1, "devices": [
            {"device_id": identifier, "name": "Loopback", "node_id": "fixture",
             "dns_name": "phone.fixture.ts.net", "rpc_token": secret},
        ]}))

    seen = []
    def respond(request):
        seen.append(request)
        if len(seen) <= 2:
            name = "android_devices" if len(seen) == 1 else "android_screenshot"
            return _tool_calls_reply(name, [(name, "call_tool", {"alias": name, "arguments": {}})])
        return _text_reply("done", "Done.")

    server, url = _start_model_server(respond)
    try:
        with TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            plan = roster({"android_browser": {}, "artifact": {}})
            with installed_services(root, url, "artifact", host_plan=plan, channel_fixture=install, state_fixture=state) as proc:
                frames = _send_socket_turn(root / "pal.sock", "Check simulated phone.")
                mapped_without_interpreter(proc.pid)
                assert "Done." in str(frames), frames
                messages = [entry["content"] for entry in seen[-1]["messages"] if entry["role"] == "tool"]
                assert identifier in str(messages[0]) and "online" in str(messages[0]), messages
                assert "registered" in str(messages[1]) and "artifact_id" in str(messages[1]), messages
                assert secret not in str(seen) and session not in str(seen)
                assert not (root / "sidecars/android_browser/data/android_companion").exists()
    finally:
        server.shutdown()
        server.server_close()


def free_port():
    import socket
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def test_installed_voice_intercom_turn_and_channel_token(sources):
    import http.client

    port = free_port()
    token = uuid4().hex + uuid4().hex
    def install(root, db):
        mount(root, db, "voice_intercom", sources / "pal-voice-intercom", "voice", "handset", port=port)

    def state(stores):
        phone = private(stores.parent, "voice_intercom") / "data/channel/voice"
        phone.mkdir(parents=True)
        (phone / "token").write_text(token)

    def ask(key):
        client = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
        try:
            client.request("POST", "/v1/turn", json.dumps({"device_id": "handset", "text": "Test voice input"}),
                           {"Authorization": "Bearer " + key, "Content-Type": "application/json"})
            response = client.getresponse()
            return response.status, json.loads(response.read())
        finally:
            client.close()

    seen = []
    def respond(request):
        seen.append(request)
        return _text_reply("voice", "Voice reply only.")

    server, url = _start_model_server(respond)
    try:
        with TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            with installed_services(root, url, host_plan=roster({}), channel_fixture=install, state_fixture=state) as proc:
                assert ask("invalid")[0] in (401, 403)
                status, result = ask(token)
                assert status == 200 and result["ok"] and result["text"] == "Voice reply only.", result
                assert len(seen) == 1 and "Test voice input" in str(seen) and token not in str(seen)
                mapped_without_interpreter(proc.pid)
    finally:
        server.shutdown()
        server.server_close()


def test_installed_websocket_bridge_real_peer_turn():
    import asyncio
    from pal.channel import EndpointConfig
    from providers.websocket_bridge.protocol import PEER_END_SENTINEL
    from providers.websocket_bridge.runtime import WebSocketBridgeEndpoint

    port = free_port()
    def install(root, db):
        mount(root, db, "websocket_bridge", Path(__file__).parents[1] / "providers/websocket_bridge",
              "petra", "lan:petra", port=port)

    async def peer_turn(remote):
        data = remote / "data/channel/pal"
        endpoint = WebSocketBridgeEndpoint(endpoint=EndpointConfig(endpoint_id="pal", channel_kind="websocket_bridge",
                                                                   binding_key="lan:pal"), socket_path=data / "channel.sock")
        endpoint.runtime_root = remote
        endpoint.data_root = data
        endpoint.binding_metadata = {"bind_host": "127.0.0.1", "bind_port": 0, "peer_url": f"ws://127.0.0.1:{port}",
                                     "reconnect_initial_delay_seconds": 0.05, "reconnect_max_delay_seconds": 0.1}
        try:
            await endpoint.start_async()
            async with asyncio.timeout(12):
                while True:
                    health = await endpoint._rpc_client(request_timeout_seconds=2).request("health")
                    if health.get("connected_peers"):
                        break
                    await asyncio.sleep(0.05)
                assert (await endpoint.send_message("Hi from the offline peer")).status == "accepted"
                while not (received := endpoint.poll()):
                    await asyncio.sleep(0.05)
                assert received[0].event.payload["text"] == "Hi from the resident\n\n--pal"
                endpoint.send_reply(received[0].response_handle, PEER_END_SENTINEL)
                while (await endpoint._rpc_client(request_timeout_seconds=2).request("health")).get("active_message_count"):
                    await asyncio.sleep(0.05)
        finally:
            await endpoint.stop_async()

    seen = []
    def respond(request):
        seen.append(request)
        return _text_reply("ws", "Hi from the resident")

    server, url = _start_model_server(respond)
    try:
        with TemporaryDirectory(dir="/tmp") as directory, TemporaryDirectory(dir="/tmp") as remote:
            root = Path(directory)
            with installed_services(root, url, host_plan=roster({}), channel_fixture=install) as proc:
                asyncio.run(peer_turn(Path(remote)))
                mapped_without_interpreter(proc.pid)
                assert len(seen) == 1 and "Hi from the offline peer" in str(seen)
    finally:
        server.shutdown()
        server.server_close()


def panels(root, sources):
    for name, source, module, manager, io in (
        ("oled_status", sources / "pal-oled/oled_status", "status_provider", "OledStatusSidecarManager",
         """def _send_payload(target, payload, **kwargs):
    if payload.get('kind') == 'snapshot':
        return json.dumps({'screen': 'OFFLINE_OLED_PANEL'})
    return record(payload)
def _sidecar_is_alive(target): return True"""),
        ("st7789_face", Path(__file__).parents[1] / "plugins/st7789_face", "face_introspection", "FaceSidecarManager",
         """def _send_command(cmd, path, **kwargs):
    if cmd == 'status':
        return json.dumps({'expression': 'OFFLINE_FACE_PANEL'})
    return record(cmd)"""),
    ):
        folder = root / "plugins/community" / name
        install_package(source, folder, "plugin")
        # Substitute only the device launch and physical panel I/O.
        with (folder / (module + ".py")).open("a") as stream:
            stream.write(f"""
import os
def record(value):
    with (Path(os.environ['PAL_PLUGIN_STATE']) / "display").open("a") as output:
        output.write(json.dumps(value) + '\\n')
    return 'OK'
{manager}.ensure_running = lambda self: 'ready'
{manager}.stop_sync = lambda self: None
{io}
""")


def test_installed_panels_observe_usage_and_emotion_no_hardware(sources):
    def install(root, db):
        panels(root, sources)

    seen = []
    def respond(request):
        seen.append(request)
        if len(seen) == 1:
            reply = _tool_calls_reply("emotion", [("pose", "show_emotion", {"emotion": "happy"})])
        elif len(seen) == 2:
            reply = _tool_calls_reply("panels", [
                ("oled", "call_tool", {"alias": "oled_status_status", "arguments": {}}),
                ("face", "call_tool", {"alias": "st7789_face_status", "arguments": {}}),
            ])
        else:
            reply = _text_reply("done", "Done.")
        reply["usage"]["prompt_tokens_details"] = {"cached_tokens": 10}
        return reply

    server, url = _start_model_server(respond)
    try:
        with TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            plan = roster({"emotion": {}, "st7789_face": {}, "oled_status": {}})
            with installed_services(root, url, "emotion", host_plan=plan, channel_fixture=install) as proc:
                mapped_without_interpreter(proc.pid)
                frames = _send_socket_turn(root / "pal.sock", "Private input.")
                assert "Done." in str(frames), frames
            assert len(seen) == 3
            messages = [row["content"] for row in seen[-1]["messages"] if row["role"] == "tool"]
            assert "OFFLINE_OLED_PANEL" in str(messages) and "OFFLINE_FACE_PANEL" in str(messages), messages
            assert all(name not in str(seen[0]["tools"]) for name in ("st7789_face_status", "oled_status_status"))
            display = (root / "sidecars/oled_status/display").read_text()
            assert "Private input" not in display
            status = [json.loads(row)["status"] for row in display.splitlines()]
            assert any(row["tool"] == "show_emotion" and row["rounds"] == "1" for row in status), status
            assert status[-1]["model"] == "offline" and status[-1]["requests"] == "3", status
            # Both tool rounds report 20 input tokens and the final answer 24.
            assert status[-1]["cache_precise"] == f"{30 / 64:.2%}" and status[-1]["ctx"].startswith("34/"), status
            assert status[-1]["activity"] == "IDLE" and status[-1]["last_turn_rounds"] == "3", status
            face = (root / "sidecars/st7789_face/display").read_text()
            assert "hold:happy" in face and "working" in face, face
    finally:
        server.shutdown()
        server.server_close()


def offline_telegram(root, db):
    checkout = Path(__file__).parents[1]
    folder = root / "channel/providers/telegram"
    shutil.copytree(checkout / "providers/telegram", folder, ignore=shutil.ignore_patterns("__pycache__"))
    sdk = folder / "sdk/telegram"
    sdk.mkdir(parents=True)
    shutil.copyfile(checkout / "tests/isolated_demo/developer/telegram_physical_sdk_fixture.py", sdk / "__init__.py")
    (sdk / "ext.py").write_text("from . import ApplicationBuilder, TypeHandler\n")
    (sdk / "request.py").write_text("from . import HTTPXRequest\n")
    (sdk / "error.py").write_text("from . import BadRequest\n")
    entry = folder / "channel_host.py"
    entry.write_text(f"import sys, os\nsys.path.insert(0, {str(sdk.parent)!r})\n"
                     "os.environ['PAL_NATIVE_TELEGRAM_FIXTURE_MODE'] = 'daily-passive'\n" + entry.read_text())
    db.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
               ("telegram-fixture", "telegram", "chat_user:100:200", 1, 4096, "MarkdownV2", 1, 1, 0, 1, 0,
                json.dumps({"bot_token": "offline-fixture-bot-token"}), "{}", "fixture", "fixture", None))


@pytest.mark.skipif(os.getenv("PAL_TEST_SHELL_NATIVE") != "1", reason="requires installed enhanced Shell")
def test_installed_complete_daily_roster(sources):
    """Cross-provider grants, recovery and frozen surface in one actual resident."""
    from tests.test_native_proactive_tools import _role_schema
    from tests.test_native_bunshin_role_reads import seed_skills

    identity = str(uuid4())
    names = (*FIRST_PARTY, "android_pairing")
    providers = (*names, "remote", "android_browser", "desktop_avatar_emotion", "oled_status", "st7789_face")
    plan = roster({name: {} for name in providers}, management=True, execution=True, memory=True, memory_writes=True)
    plan["role_models"] = {"endpoints": ["fixture-offline"], "environment": ["PAL_SYNTHETIC_HOST_KEY"]}

    def install(root, db):
        _role_schema(root, db)
        panels(root, sources)
        phone(root, db, sources, identity)
        offline_telegram(root, db)
        install_package(sources / "pal-android/pal_plugin/android_browser", root / "plugins/community/android_browser", "plugin")
        shutil.copytree(sources / "desktop_avatar/plugin", root / "plugins/community/desktop_avatar_emotion",
                        ignore=shutil.ignore_patterns("__pycache__"))
        mount(root, db, "desktop_avatar", sources / "desktop_avatar/server", "avatar", "desktop")
        mount(root, db, "voice_intercom", sources / "pal-voice-intercom", "voice", "handset", port=free_port())
        mount(root, db, "websocket_bridge", Path(__file__).parents[1] / "providers/websocket_bridge",
              "petra", "lan:petra", port=free_port())

    def initialize(stores):
        phone_state(stores, identity)
        seed_skills(stores)
        voice = private(stores.parent, "voice_intercom") / "data/channel/voice"
        voice.mkdir(parents=True)
        (voice / "token").write_text(uuid4().hex + uuid4().hex)

    seen = []
    queue = []
    def respond(request):
        seen.append(request)
        if queue:
            return _tool_calls_reply(f"tool-{len(seen)}", [queue.pop(0)])
        return _text_reply(f"done-{len(seen)}", "Roster checked.")

    server, url = _start_model_server(respond)
    memcheck = os.environ.get("PAL_USB_MEMCHECK")
    metrics_directory = os.environ.get("PAL_USB_METRICS")
    try:
        with TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            archives = os.environ.get("PAL_TEST_DAILY_PACKAGES")
            if archives:
                install_daily_archives(Path(os.environ["PAL_NATIVE_RELEASE_TEST_PREFIX"]), root, archives)
            for restart in (False, True):
                ready = {}
                check = Path(memcheck) / f"daily-{int(restart)}" if memcheck else None
                with installed_services(root, url, *names, memory=True, management=True, shell_execution=not archives,
                                        host_plan=plan, restart=restart, public_cli=not memcheck, ready_event=ready,
                                        memcheck_dir=check, channel_fixture=install, state_fixture=initialize) as proc:
                    mapped_without_interpreter(proc.pid)
                    if metrics_directory:
                        from scripts.native.live.benchmark_plugin_switch import metrics
                        start_sample = metrics(proc.pid)
                    assert ready["restored"] == restart, ready
                    assert set(ready["channel_endpoints"]) == {
                        "fixture-socket", "telegram-fixture", "phone", "avatar", "voice", "petra",
                    }, ready
                    previous = len(seen)
                    tag = "warm" if restart else "cold"
                    queue.extend([
                        # Probe the enhanced shell directly, including after restart.
                        (tag + "-shell", "run_shell", {"tty": True, "cmd": "test -t 1 && printf 'DAILY_%s' SHELL_OK"}),
                        (tag + "-expression", "show_emotion", {"emotion": "happy"}),
                        (tag + "-swap", "call_tool", {"alias": "manage_plugin",
                                                      "arguments": {"name": "skill", "operation": "reload"}}),
                        (tag + "-manual", "call_tool", {"alias": "read_skill", "arguments": {"name": "demo.guide", "include_manual": True}}),
                        (tag + "-memory", "call_tool", {"alias": "inspect_memory_state", "arguments": {}}),
                        (tag + "-tasks", "list_proactive_tasks", {}),
                    ])
                    frames = _send_socket_turn(root / "pal.sock", "Private daily gate.", tag)
                    assert "Roster checked." in str(frames) and not queue, frames
                    assert len(seen) == previous + 7
                    for req, markers in zip(seen[previous + 1:], (
                        ("DAILY_SHELL_OK",), ("desktop_avatar:avatar", "accepted"),
                        ('"logical_unload_committed":true',), ("guide-from-skill-617",),
                        ('"fact_count":2',), ('"items":[]',),
                    ), strict=True):
                        message = req["messages"][-1]
                        assert message["role"] == "tool"
                        assert all(marker in str(message["content"]) for marker in markers), message
                    mapped_without_interpreter(proc.pid)
                    if metrics_directory:
                        samples = {"ready": start_sample, "after_turn": metrics(proc.pid)}
                        with (Path(metrics_directory) / f"daily-{tag}.json").open("x") as out:
                            json.dump(samples, out, indent=2)
                assert "hold:happy" in (root / "sidecars/st7789_face/display").read_text()
                assert "Private daily gate" not in (root / "sidecars/oled_status/display").read_text()
            assert all(req["tools"] == seen[0]["tools"] for req in seen)
            assert "offline-fixture-bot-token" not in str(seen)
    finally:
        server.shutdown()
        server.server_close()
