"""Forward and reverse activation using previous and candidate offline installations."""
from contextlib import closing
import json
import os
from pathlib import Path
import sqlite3
import subprocess
from tempfile import TemporaryDirectory

import pytest

from tests.isolated_demo.developer.test_native_active_tools import (
    _message_texts, _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
)
from tests.isolated_demo.developer.test_native_bundle_deployment import _seed
from tests.native_service_fixture import installed_services


def _predecessor(root, url, prefix):
    from peewee import SqliteDatabase
    from pal.skill.models import SkillModel

    database = _seed(root, url)
    with closing(sqlite3.connect(database)) as db, db:
        db.execute("UPDATE llm_endpoints SET context_window=65536")
        db.execute("DELETE FROM channel_endpoints")
        db.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                   ("local", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0,
                    "{}", "{}", "created", "original", None))
    db = SqliteDatabase(database)
    with db, db.bind_ctx([SkillModel], bind_refs=False, bind_backrefs=False):
        db.create_tables([SkillModel])
        db.execute_sql("""INSERT INTO behavior_skills(skill_id,module_id,title,summary,manual_text,source_kind,
            activation_terms_blob,capability_refs_blob,metadata_blob,enabled,created_at,updated_at)
            VALUES('demo.guide','owner','Guide','Local manual','old-manual-617','instructed',
                '[]','[]','{"status":"active"}',1,'2030-01-01','2030-01-01')""")
    (root / "config").mkdir(exist_ok=True)
    old = json.dumps({"modules": ["pal.plugins_builtin.skill.native_tools", "pal.plugins.native_tools"]})
    (root / "config/native_tool_providers.json").write_text(old)
    folder = root / "plugins/_builtin/skill"
    folder.mkdir(parents=True)
    module, = prefix.glob("lib/python*/site-packages/pal/plugins_builtin/skill/plugin.toml")
    (folder / "plugin.toml").write_bytes(module.read_bytes())
    return old


def test_previous_installation_offline_migrate_start_and_return(monkeypatch):
    """No way for the new writer to accidentally keep using the old root."""
    previous = os.environ.get("PAL_NATIVE_PREVIOUS_TEST_PREFIX")
    native = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if not previous or not native:
        pytest.skip("requires two isolated installation prefixes")
    assert Path(previous).resolve() != Path(native).resolve()
    seen = []

    def respond(req):
        n = len(seen)
        seen.append(req)
        if n % 2 == 0:
            return _tool_calls_reply(f"lookup{n}", [(f"guide{n}", "call_tool", {
                "alias": "read_skill", "arguments": {"name": "demo.guide", "include_manual": True},
            })])
        return _text_reply(f"done{n}", f"Manual read {n}.")

    def move(source, destination, *options):
        data = subprocess.check_output([Path(native) / "bin/python", "-I", "-m", "pal.plugins.migration",
                                        "--runtime-root", source, "--candidate-root", destination, *options],
                                       text=True, cwd=source.parent, timeout=30)
        assert json.loads(data)["destination"] == str(destination)

    def check(prefix, root, marker, restored):
        current = len(seen)
        ready = {}
        monkeypatch.setenv("PAL_NATIVE_RELEASE_TEST_PREFIX", prefix)
        with installed_services(root, url, restart=True, public_cli=True, ready_event=ready):
            assert ready["restored"] is restored
            frames = _send_socket_turn(root / "pal.sock", "Read demo.guide.", f"test-{current}")
            assert f"Manual read {current + 1}." in str(frames), frames
            assert len(seen) == current + 2
            message = next(m for m in seen[-1]["messages"] if m.get("tool_call_id") == f"guide{current}")
            assert marker in _message_texts({"messages": [message]}), message
            if restored:
                assert f"Manual read {current - 1}." in _message_texts(seen[current])

    server, url = _start_model_server(respond)
    try:
        with TemporaryDirectory(dir="/tmp") as tmp:
            old, new, back = (Path(tmp) / name for name in ("source", "candidate", "rollback"))
            plan = _predecessor(old, url, Path(previous))
            check(previous, old, "old-manual-617", False)
            move(old, new)
            with closing(sqlite3.connect(new / "sidecars/skill/pal.sqlite3")) as db, db:
                assert db.execute("UPDATE behavior_skills SET manual_text='new-manual-934' WHERE skill_id='demo.guide'").rowcount == 1
            check(native, new, "new-manual-934", True)
            move(new, back, "--rollback")
            assert (back / "config/native_tool_providers.json").read_text() == plan
            assert not (back / "sidecars").exists()
            check(previous, back, "new-manual-934", True)
            with closing(sqlite3.connect((old / "pal.sqlite3").as_uri() + "?mode=ro", uri=True)) as db:
                assert db.execute("SELECT manual_text FROM behavior_skills WHERE skill_id='demo.guide'").fetchone() == ("old-manual-617",)
    finally:
        server.shutdown()
        server.server_close()
