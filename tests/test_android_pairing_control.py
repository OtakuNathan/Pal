import asyncio
import json
import sqlite3

from pal.plugins.native_controls import Callbacks
from pal.plugins_builtin.android_pairing import native_tools


def test_human_only_pairing_command(tmp_path, monkeypatch):
    with sqlite3.connect(tmp_path / "pal.sqlite3") as db:
        db.execute("CREATE TABLE pal_runtime_settings(setting_key, setting_value)")
    def unexpected(*args):
        raise AssertionError("must not register a model tool")
    session = native_tools.register_service_native_tools(unexpected, tmp_path, unexpected)
    callbacks = Callbacks(1, session.control_commands, tuple(session.control_action_handlers.items()))
    assert callbacks.describe("android_pairing")["commands"][0]["name"] == "android_pair"

    def invoke(args):
        parsed = callbacks.parse(1, dict(name="android_pair", argv=args, text="/android_pair", source="socket"))
        return json.loads(asyncio.run(callbacks.execute(1, json.loads(parsed))))["replies"][0]

    assert "用法" in invoke(["bad"])
    assert "未收到" in invoke([])

    async def request(client, method):
        assert client.unix_only and method == "open_pairing"
        return {"message": "one-time pairing instructions"}
    monkeypatch.setattr(native_tools.SidecarRpcClient, "request", request)
    assert invoke([]) == "one-time pairing instructions"


def test_installed_command_without_channel(tmp_path):
    import shutil
    from pathlib import Path
    from tests.native_service_fixture import installed_services
    from tests.isolated_demo.developer.test_native_active_tools import _send_socket_turn

    def install(directory):
        shutil.copytree(Path(native_tools.__file__).parent, directory / "android_pairing", dirs_exist_ok=True)

    with installed_services(tmp_path, "http://127.0.0.1:1/v1", "android_pairing", package_fixture=install):
        frames = _send_socket_turn(tmp_path / "pal.sock", "/android_pair", "pair")
        assert any("未收到配对回执" in frame.get("text", "") for frame in frames), frames
