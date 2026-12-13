"""Actual native cold endpoint replacement; private catalogue, no provider access."""
from __future__ import annotations

from contextlib import closing
import fcntl
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import sys

import pytest

from pal.packages.process import runtime_lease
from tests.isolated_demo.developer.test_native_endpoint_inspect import app
from tests.isolated_demo.developer.test_native_endpoint_insert import declaration, invoke
from tests.isolated_demo.developer.test_native_endpoint_mutation import diagnostic, setup, dump_state
from tests.isolated_demo.developer.test_native_endpoint_presentation import endpoint_rows
from tests.isolated_demo.developer.test_native_endpoint_replacement_check import check
from tests.isolated_demo.developer.test_native_public_launch import public_configuration


def replace(root, target):
    return check(root, target, operation="replace")


def seeded(root):
    setup(root)
    source = declaration()
    result = invoke(root)
    assert result.returncode == 0, result.stderr
    return source


def assert_exact_row(root, source, target):
    row = endpoint_rows(root)[target["endpoint_id"]]
    assert row["created_at"] == source["created_at"] and row["updated_at"]
    for key, value in target.items():
        actual = row[key]
        if key.endswith("_blob"):
            actual = json.loads(actual)
        assert actual == value, (key, actual, value)


def test_native_replace_exact_declared_row_and_keep_settings(tmp_path):
    source = seeded(tmp_path)
    before = endpoint_rows(tmp_path)
    unchanged = dump_state(tmp_path)[1:]
    target = {**source, "display_name": "新名称", "context_window": 8192, "max_output_tokens": 128,
              "notes": "updated", "priority": -4}
    result = replace(tmp_path, target)
    assert result.returncode == 0 and "declaration replaced" in result.stdout, result
    assert_exact_row(tmp_path, before["fixture-new"], target)
    assert {k: v for k, v in endpoint_rows(tmp_path).items() if k != "fixture-new"} == {
        k: v for k, v in before.items() if k != "fixture-new"}
    assert dump_state(tmp_path)[1:] == unchanged

    # Route-changing replacement has to prove absence under the existing
    # lifecycle fence. It never changes active selection or stored keys.
    changed = {**target, "base_url": target["base_url"] + "/changed", "thinking_levels_blob": ["off"]}
    path = tmp_path / "public-replacement.json"
    path.write_text(json.dumps(changed))
    result = public_configuration(app(), "llm", "replace", "--declaration", path, "--runtime-root", tmp_path)
    assert result.returncode == 0, result
    assert_exact_row(tmp_path, before["fixture-new"], changed)
    assert dump_state(tmp_path)[1:] == unchanged
    lock = tmp_path / "data/.bunshin-lifecycle.lock"
    with lock.open("a+b") as stream:
        fcntl.flock(stream.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)


def test_native_replace_matches_pinned_legacy_repository(tmp_path):
    native, portable = tmp_path / "native", tmp_path / "legacy"
    source = seeded(native)
    shutil.copytree(native, portable)
    legacy_path = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not legacy_path:
        pytest.skip("independent pinned Python repository required")
    legacy = Path(legacy_path).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    target = {**source, "display_name": "更名", "notes": "different", "priority": 6, "context_window": 8192}
    old = endpoint_rows(native)["fixture-new"]
    actual = replace(native, target)
    assert actual.returncode == 0, actual.stderr
    prior = subprocess.run([sys.executable, "-c", """
import json, sys
from pathlib import Path
from pal.foundation.persistence import PalV2Database
from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
from pal.llm.repository import LLMEndpointRepository
database = PalV2Database(Path(sys.argv[1]))
database.initialize((LLMEndpointModel, PalRuntimeSettingModel))
try:
    LLMEndpointRepository().upsert(**json.loads(sys.stdin.read()))
finally:
    database.close()
""", str(portable / "pal.sqlite3")], input=json.dumps(target), text=True, capture_output=True,
        cwd=legacy, env=dict(os.environ, PYTHONPATH=str(legacy / "src")), timeout=15)
    assert prior.returncode == 0, prior.stderr
    assert_exact_row(native, old, target)
    assert_exact_row(portable, old, target)
    assert dump_state(native)[1:] == dump_state(portable)[1:]


def test_native_replace_refuses_conflicting_lifecycle_and_unverified_role_data(tmp_path):
    source = seeded(tmp_path)
    target = {**source, "base_url": source["base_url"] + "/changed"}
    before = dump_state(tmp_path)
    lock = tmp_path / "data/.bunshin-lifecycle.lock"
    lock.parent.mkdir()
    with lock.open("a+b") as stream:
        fcntl.flock(stream.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
        result = replace(tmp_path, target)
        assert result.returncode == 2 and diagnostic(result)["stage"] == "role_history", result
    assert dump_state(tmp_path) == before
    roles = lock.parent / "bunshin"
    roles.mkdir()
    result = replace(tmp_path, target)
    assert result.returncode == 2 and json.loads(result.stdout)["role_history_unverified"] is True
    assert dump_state(tmp_path) == before
    # Presentation/equivalent route changes do not alter replay identity.
    result = replace(tmp_path, {**source, "notes": "same route"})
    assert result.returncode == 0, result
    assert endpoint_rows(tmp_path)["fixture-new"]["notes"] == "same route"


@pytest.mark.parametrize("case,stage", [
    ("abort", "endpoint"), ("ignore", "endpoint"), ("rewrite", "verify"), ("other_write", "verify"),
    ("missing", "missing"), ("lease", "root_lock"), ("marker", "endpoint_migration"), ("policy", "policy"),
    ("deferred_commit", "commit"),
])
def test_native_replace_failure_preserves_catalogue(tmp_path, case, stage):
    source = seeded(tmp_path)
    target = {**source, "notes": "new", "priority": -8}
    triggers = {
        "abort": "CREATE TRIGGER fail_replace BEFORE UPDATE ON llm_endpoints BEGIN SELECT RAISE(ABORT,'fixture'); END",
        "ignore": "CREATE TRIGGER skip_replace BEFORE UPDATE ON llm_endpoints BEGIN SELECT RAISE(IGNORE); END",
        "rewrite": "CREATE TRIGGER rewrite_replace AFTER UPDATE ON llm_endpoints BEGIN UPDATE llm_endpoints SET notes='rewritten' WHERE endpoint_id=NEW.endpoint_id; END",
        "other_write": "CREATE TRIGGER other_replace AFTER UPDATE ON llm_endpoints BEGIN UPDATE llm_endpoints SET notes='changed other' WHERE endpoint_id='fixture-z'; END",
    }
    if case in triggers:
        with closing(sqlite3.connect(tmp_path / "pal.sqlite3")) as db, db:
            db.execute(triggers[case])
    elif case == "deferred_commit":
        # A deferred reference fails at COMMIT rather than UPDATE and must
        # leave the exact old row in place.
        with closing(sqlite3.connect(tmp_path / "pal.sqlite3")) as db, db:
            db.execute("PRAGMA foreign_keys=ON")
            db.execute("UPDATE llm_endpoints SET notes='fixture prior' WHERE endpoint_id='fixture-new'")
            db.execute("CREATE UNIQUE INDEX fixture_note_identity ON llm_endpoints(notes)")
            db.execute("CREATE TABLE fixture_ref(note TEXT REFERENCES llm_endpoints(notes) DEFERRABLE INITIALLY DEFERRED)")
            db.execute("INSERT INTO fixture_ref VALUES ('fixture prior')")
    elif case == "missing":
        target.update(endpoint_id="fixture-missing", model_id="missing")
    elif case == "marker":
        (tmp_path / "endpoint-id-migration.json").write_text("{}")
    elif case == "policy":
        target["wire_shape"] = "unknown"
    before = dump_state(tmp_path)
    if case == "lease":
        with runtime_lease(tmp_path):
            result = replace(tmp_path, target)
    else:
        result = replace(tmp_path, target)
    assert result.returncode == 2 and diagnostic(result)["stage"] == stage, result
    assert diagnostic(result)["extent"] == 0
    assert dump_state(tmp_path) == before


def test_first_binding_only_adds_a_verified_image_and_checks_history(tmp_path):
    target = seeded(tmp_path)
    old = dict(target["capabilities_blob"])
    del old["native_model"]
    with closing(sqlite3.connect(tmp_path / "pal.sqlite3")) as db, db:
        db.execute("UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id=?",
                   (json.dumps(old), target["endpoint_id"]))
    before = dump_state(tmp_path)
    source = endpoint_rows(tmp_path)[target["endpoint_id"]]
    for invalid in (
        {**target, "credential_ref": "different"},
        {**target, "base_url": target["base_url"] + "/changed"},
        {**target, "thinking_levels_blob": ["off"]},
        {**target, "capabilities_blob": {"native_model": target["capabilities_blob"]["native_model"]}},
        {**target, "capabilities_blob": {**old, "native_model": {
            "assembly": "unregistered_assembly", "replay_contract": "fixture:1"}}},
        {**target, "capabilities_blob": {**target["capabilities_blob"], "catalog_extension": {"wide": 2**150 + 18}}},
    ):
        rejected = replace(tmp_path, invalid)
        assert rejected.returncode == 2 and diagnostic(rejected)["stage"] == "policy"
        assert dump_state(tmp_path) == before
    observed = check(tmp_path, target)
    assert observed.returncode == 0, observed.stderr
    result = json.loads(observed.stdout)
    assert result["route_changed"] and result["resident_history_checked"]
    assert dump_state(tmp_path) == before
    role = tmp_path / "data/bunshin/bunshin.sqlite3"
    role.parent.mkdir(parents=True, exist_ok=True)
    role.touch()
    blocked = replace(tmp_path, target)
    assert blocked.returncode == 2 and json.loads(blocked.stdout)["role_history_unverified"]
    assert dump_state(tmp_path) == before
    role.unlink()
    role.parent.rmdir()
    saved = replace(tmp_path, target)
    assert saved.returncode == 0, saved.stderr
    assert_exact_row(tmp_path, source, target)
    assert dump_state(tmp_path)[1:] == before[1:]


@pytest.mark.parametrize("existing", [None, {}, {"assembly": "unknown", "replay_contract": "old"}])
def test_malformed_or_unknown_binding_is_never_treated_as_absent(tmp_path, existing):
    target = seeded(tmp_path)
    old = {**target["capabilities_blob"], "native_model": existing}
    with closing(sqlite3.connect(tmp_path / "pal.sqlite3")) as db, db:
        db.execute("UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id=?",
                   (json.dumps(old), target["endpoint_id"]))
    before = dump_state(tmp_path)
    for operation in ("check-replacement", "replace"):
        refused = check(tmp_path, target, operation=operation)
        assert refused.returncode == 2
        assert diagnostic(refused)["extent"] == 0
        assert dump_state(tmp_path) == before


def test_first_binding_changes_only_the_missing_contract(tmp_path):
    source = seeded(tmp_path)
    binding = {"endpoint_id": source["endpoint_id"], "wire_shape": source["wire_shape"],
               "native_model": source["capabilities_blob"]["native_model"]}
    raw = '{"catalog_extension": {"wide": %d, "text": "},", "value": 1.250e+02} }' % (2**150 + 17)
    with closing(sqlite3.connect(tmp_path / "pal.sqlite3")) as db, db:
        db.execute("UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id=?", (raw, source["endpoint_id"]))
    before = dump_state(tmp_path)
    row = endpoint_rows(tmp_path)[source["endpoint_id"]]
    path = tmp_path / "first.json"

    def run(op, *extra):
        return public_configuration(app(), "llm", op, "--first-binding", path, *extra, "--runtime-root", tmp_path)

    valid = json.dumps(binding)
    for invalid in (
        json.dumps({**binding, "credential_ref": "wrong"}),
        json.dumps({**binding, "wire_shape": "openai_response"}),
        json.dumps({**binding, "native_model": {}}),
        valid.replace("default_assembly", "unknown_assembly"),
        '{"endpoint_id":"fixture-new",' + valid[1:],
    ):
        path.write_text(invalid)
        for operation in ("check-replacement", "replace"):
            assert run(operation).returncode != 0
            assert dump_state(tmp_path) == before
    path.write_text(valid)
    assert run("add").returncode != 0
    for flag in ("--first-binding", "--declaration"):
        assert run("replace", flag, path).returncode != 0
    observed = run("check-replacement")
    assert observed.returncode == 0, observed
    report = json.loads(observed.stdout)
    assert report["route_changed"] and report["resident_history_checked"] and report["extent"] == 0
    assert dump_state(tmp_path) == before
    applied = run("replace")
    assert applied.returncode == 0, applied
    updated = endpoint_rows(tmp_path)[source["endpoint_id"]]
    assert updated["capabilities_blob"].startswith(raw[:-1] + ",")
    assert_exact_row(tmp_path, row, {**source, "capabilities_blob": {
        **json.loads(raw), "native_model": binding["native_model"]}})
    after = dump_state(tmp_path)
    assert after[1:] == before[1:]
    assert run("replace").returncode != 0
    assert dump_state(tmp_path) == after
