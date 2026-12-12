"""Dreaming human controls through the installed resident and private socket."""
import json
from pathlib import Path
import sqlite3
import tempfile

from pal.execution import native_tool_facet as facet
from tests.isolated_demo.developer.test_native_active_tools import _send_socket_turn, _start_model_server, _text_reply
from tests.isolated_demo.developer.test_native_memory_review_control import _legacy
from tests.native_service_fixture import installed_services


ORACLE = """
import json, sys
from pathlib import Path
from pal.memory.dreaming.service import DreamingService
from pal.memory.dreaming.contracts import DreamingConfig
from pal.memory.storage import MemoryStorage
root = Path(sys.argv[1])
storage = MemoryStorage(root, read_only=True)
service = DreamingService(storage=storage, provider=None, llm=None, config=DreamingConfig.load(root, storage=storage))
print(json.dumps([service.status(), service.status("missing"), service.status()["current_configuration"]]))
"""


def test_dreaming_requires_installed_control_binding(tmp_path):
    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({
        "modules": ["pal.plugins_builtin.dreaming.native_tools"],
    }))
    assert facet.open_tool_facet(str(tmp_path)) == 1
    for candidate in (("dreaming", "1.0.0", True, (), False), ("dreaming", "1.0.1", True, (), True)):
        assert facet.open_installed_tool_facet(str(tmp_path), "", (candidate,)) == 1


def test_dreaming_installed_controls():
    requests = []

    def respond(request):
        requests.append(request)
        return _text_reply("unexpected", "unexpected")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            with installed_services(root, url, "dreaming", memory=True, public_cli=True):
                def send(text):
                    frames = _send_socket_turn(root / "pal.sock", "/dreaming " + text, "inspect-" + text.replace(" ", "-"))
                    return "".join(f.get("text", "") for f in frames) or str(frames)

                expected = _legacy(root, ORACLE, {})
                for command, value in zip(("status", "report missing", "config"), expected, strict=True):
                    actual = send(command)
                    assert actual == json.dumps(value, indent=2, ensure_ascii=False), actual
                assert "read-only" in send("start")
                with sqlite3.connect(root / "memory/archive.sqlite3") as db:
                    assert db.execute("SELECT count(*) FROM dreaming_runs").fetchone() == (0,)
            with sqlite3.connect(root / "memory/archive.sqlite3") as db:
                db.execute("INSERT INTO dreaming_runs(run_id,status,source_generation,report_json,created_at,updated_at) "
                           "VALUES(?,?,?,?,?,?)", ("done", "completed", "initial", '{"note":"已完成"}', "a", "b"))
                db.execute("INSERT OR REPLACE INTO memory_settings VALUES('dreaming_config',?)", ('{"neighbors":9}',))
            with installed_services(root, url, "dreaming", memory=True, public_cli=True, restart=True):
                expected = _legacy(root, ORACLE, {})
                assert send("report done") == json.dumps(expected[0], indent=2, ensure_ascii=False)
                assert send("config") == json.dumps(expected[2], indent=2, ensure_ascii=False)
            assert not requests
    finally:
        server.shutdown()
        server.server_close()


def test_dreaming_generation_has_no_model_tools(tmp_path):
    module = "pal.plugins_builtin.dreaming.native_tools"
    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({"modules": [module]}))
    root = str(tmp_path)
    assert facet.open_installed_tool_facet(root, "", (("dreaming", "1.0.0", True, (), True),)) == 0
    try:
        assert json.loads(facet.describe_tool_facet(root))["tools"] == []
        for generation, attached in enumerate((False, True), start=2):
            table = json.loads(facet.stage_tool_generation(root, generation - 1, generation, module, attached))
            assert table.get("tools") == [], table
            assert [item["owner"] for item in table.get("controls", [])] == (["dreaming"] if attached else [])
            assert facet.release_tool_generation(root, generation - 1) == 0
    finally:
        assert facet.close_tool_facet(root) == 0
