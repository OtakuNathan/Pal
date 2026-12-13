"""Actual Native offline endpoint presentation transaction and legacy parity."""
from contextlib import closing
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import sys

import pytest

from pal.packages.process import runtime_lease
from tests.isolated_demo.developer.test_native_endpoint_inspect import app, invoke as list_endpoints
from tests.isolated_demo.developer.test_native_endpoint_mutation import diagnostic, dump_state, setup


def update(root, endpoint, *flags):
    command = [str(app()), "llm", "update", endpoint, "--runtime-root", str(root), *flags]
    if os.environ.get("PAL_NATIVE_ENDPOINT_PRESENTATION_MEMCHECK") == "1":
        command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                   "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *command]
    result = subprocess.run(command, capture_output=True, text=True,
                            env=dict(os.environ, PYTHONPATH="/not-a-python-runtime"), timeout=30)
    assert result.returncode != 99, result.stderr
    return result


def endpoint_rows(root):
    with closing(sqlite3.connect(root / "pal.sqlite3")) as db:
        db.row_factory = sqlite3.Row
        return {row["endpoint_id"]: dict(row) for row in db.execute("SELECT * FROM llm_endpoints")}


def without_timestamps(row):
    return {key: value for key, value in row.items() if key not in {"created_at", "updated_at"}}


def test_native_presentation_update_changes_only_requested_fields(tmp_path):
    setup(tmp_path)
    before = endpoint_rows(tmp_path)
    settings_and_secrets = dump_state(tmp_path)[1:]
    result = update(tmp_path, "fixture-茶-model", "--display-name", "新名字 🌈", "--notes", "备注\n第二行",
                    "--priority", "-3")
    assert result.returncode == 0, result.stderr
    assert "SYNTHETIC_NEVER_READ" not in result.stdout + result.stderr
    expected = before["fixture-茶-model"].copy()
    expected.update(display_name="新名字 🌈", notes="备注\n第二行", priority=-3)
    after = endpoint_rows(tmp_path)
    assert after["fixture-茶-model"]["created_at"] == expected["created_at"]
    assert without_timestamps(after["fixture-茶-model"]) == without_timestamps(expected)
    assert {key: row for key, row in after.items() if key != "fixture-茶-model"} == {
        key: row for key, row in before.items() if key != "fixture-茶-model"}
    assert dump_state(tmp_path)[1:] == settings_and_secrets
    listing = list_endpoints(tmp_path, "--all", "--json")
    assert listing.returncode == 0, listing.stderr
    view = json.loads(listing.stdout)
    assert view["active_endpoint_id"] == "fixture-z"
    assert view["items"][0]["endpoint_id"] == "fixture-茶-model"
    assert view["items"][0]["capabilities"]["catalog_extension"]["wide"] == 2**150 + 17
    result = update(tmp_path, "fixture-茶-model", "--clear-display-name", "--clear-notes", "--priority", "0")
    assert result.returncode == 0, result.stderr
    expected.update(display_name=None, notes=None, priority=0)
    assert without_timestamps(endpoint_rows(tmp_path)["fixture-茶-model"]) == without_timestamps(expected)
    assert dump_state(tmp_path)[1:] == settings_and_secrets


@pytest.mark.parametrize("flags", [
    (), ("--wire-shape", "openai_completion"), ("--base-url", "https://example.invalid"),
    ("--credential-ref", "forbidden"), ("--enabled",), ("--display-name", "x", "--clear-display-name"),
    ("--priority", "9223372036854775808"), ("--priority", "1", "--priority", "2"),
])
def test_native_presentation_refuses_nonpresentation_and_invalid_cli(tmp_path, flags):
    setup(tmp_path)
    before = dump_state(tmp_path)
    assert update(tmp_path, "fixture-z", *flags).returncode == 2
    assert dump_state(tmp_path) == before


@pytest.mark.parametrize("case,stage", [
    ("abort", "endpoint"), ("ignore", "endpoint"), ("rewrite", "verify"),
    ("other_write", "verify"), ("missing", "missing"), ("marker", "endpoint_migration"),
    ("held_lease", "root_lock"),
])
def test_native_presentation_failure_is_not_applied(tmp_path, case, stage):
    setup(tmp_path)
    triggers = {
        "abort": "CREATE TRIGGER reject_update BEFORE UPDATE ON llm_endpoints BEGIN SELECT RAISE(ABORT,'fixture'); END",
        "ignore": "CREATE TRIGGER ignore_update BEFORE UPDATE ON llm_endpoints BEGIN SELECT RAISE(IGNORE); END",
        "rewrite": "CREATE TRIGGER rewrite_update AFTER UPDATE ON llm_endpoints BEGIN UPDATE llm_endpoints SET base_url='https://example.invalid/changed' WHERE endpoint_id=NEW.endpoint_id; END",
        "other_write": "CREATE TRIGGER other_update AFTER UPDATE ON llm_endpoints BEGIN UPDATE pal_runtime_settings SET setting_value='changed' WHERE setting_key='unrelated.setting'; END",
    }
    if case in triggers:
        with closing(sqlite3.connect(tmp_path / "pal.sqlite3")) as db, db:
            db.execute(triggers[case])
    if case == "marker":
        (tmp_path / "endpoint-id-migration.json").write_text('{"opaque":"private marker"}')
    before = dump_state(tmp_path)
    if case == "held_lease":
        with runtime_lease(tmp_path):
            result = update(tmp_path, "fixture-z", "--notes", "not applied")
    else:
        result = update(tmp_path, "missing" if case == "missing" else "fixture-z", "--notes", "not applied")
    assert result.returncode == 2 and not result.stdout
    receipt = diagnostic(result)
    assert receipt["stage"] == stage and receipt["extent"] == 0
    assert dump_state(tmp_path) == before


def test_native_presentation_values_match_exact_pinned_legacy_repository(tmp_path):
    path = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not path:
        pytest.skip("pinned independent legacy checkout not supplied")
    legacy = Path(path).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    native_root = tmp_path / "native"
    old_root = tmp_path / "old"
    setup(native_root)
    shutil.copytree(native_root, old_root)
    result = update(native_root, "fixture-茶-model", "--display-name", "新名字", "--notes", "备注", "--priority", "-4")
    assert result.returncode == 0, result.stderr
    previous = subprocess.run([sys.executable, "-c", """
import sys
from pathlib import Path
from pal.foundation.persistence import PalV2Database
from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
from pal.llm.repository import LLMEndpointRepository
db = PalV2Database(Path(sys.argv[1]))
db.initialize((LLMEndpointModel, PalRuntimeSettingModel))
try:
    LLMEndpointRepository().upsert(provider='fixture', model_id='茶-model',
                                   display_name='新名字', notes='备注', priority=-4)
finally:
    db.close()
""", str(old_root / "pal.sqlite3")], capture_output=True, text=True, cwd=legacy,
                              env=dict(os.environ, PYTHONPATH=str(legacy / "src")), timeout=15)
    assert previous.returncode == 0, previous.stderr
    def semantic(root):
        result = {}
        for key, row in endpoint_rows(root).items():
            value = without_timestamps(row)
            for field in ("thinking_levels_blob", "input_modalities_blob", "output_modalities_blob", "capabilities_blob"):
                value[field] = json.loads(value[field])
            result[key] = value
        return result
    assert semantic(native_root) == semantic(old_root)
    assert dump_state(native_root)[1:] == dump_state(old_root)[1:]


def test_native_presentation_rejects_invalid_utf8_without_mutation(tmp_path):
    setup(tmp_path)
    before = dump_state(tmp_path)
    command = [os.fsencode(app()), b"llm", b"update", b"fixture-z", b"--runtime-root",
               os.fsencode(tmp_path), b"--display-name", b"\xff"]
    result = subprocess.run(command, capture_output=True, text=True, timeout=15)
    assert result.returncode == 2
    assert diagnostic(result)["stage"] == "input"
    assert dump_state(tmp_path) == before
