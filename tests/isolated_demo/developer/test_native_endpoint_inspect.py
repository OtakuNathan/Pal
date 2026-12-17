"""Actual independent, read-only endpoint inventory against the legacy CLI."""
import hashlib
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys

import pytest

from pal.foundation.persistence import PalV2Database
from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
from pal.llm.repository import LLMEndpointRepository, RuntimeSettingRepository


def app():
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build or not (Path(build) / "pal-native").is_file():
        pytest.skip("independent native bootstrap not built")
    # Drivers hand the image and assembly paths to the model registry,
    # which refuses relative paths.
    return Path(build).resolve() / "pal-native"


def invoke(root, *flags):
    command = [str(app()), "llm", "list", "--runtime-root", str(root), *flags]
    if os.environ.get("PAL_NATIVE_ENDPOINT_INSPECT_MEMCHECK") == "1":
        command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                   "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *command]
    result = subprocess.run(command, capture_output=True, text=True,
                            env=dict(os.environ, PYTHONPATH="/not-a-python-runtime"), timeout=30)
    assert result.returncode != 99, result.stderr
    return result


def legacy(root, *flags):
    path = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not path:
        pytest.skip("pinned independent legacy checkout not supplied")
    root_legacy = Path(path).resolve()
    assert subprocess.check_output(["git", "-C", str(root_legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    return subprocess.run(
        [sys.executable, "-m", "pal.main", "llm", "list", "--runtime-root", str(root), *flags],
        cwd=root_legacy, env=dict(os.environ, PYTHONPATH=str(root_legacy / "src")),
        capture_output=True, text=True, timeout=15)


def seed(root, *, empty=False):
    database = PalV2Database(root / "pal.sqlite3")
    database.initialize((LLMEndpointModel, PalRuntimeSettingModel))
    try:
        if empty:
            return
        repository = LLMEndpointRepository()
        for provider, model, priority, enabled, shape in (
            ("fixture", "茶-model", 1, True, "openai_completion"),
            ("fixture", "z", 0, True, "openai_response"),
            ("other", "a", 0, True, "gemini_interactions"),
            ("fixture", "disabled", -1, False, "anthropic_messages"),
        ):
            repository.upsert(provider=provider, model_id=model, wire_shape=shape,
                base_url="https://example.invalid/v1", auth_kind="api_key_ref",
                credential_ref="SYNTHETIC_NEVER_READ", display_name="测试 🌈",
                thinking_levels_blob=["off", "high"], default_thinking_level="off",
                context_window=100000, max_output_tokens=1500, priority=priority, enabled=enabled,
                capabilities_blob={"catalog_extension": {"wide": 2**150 + 17, "opaque": [None, -0.0, "中文"]}})
        RuntimeSettingRepository().set_active_llm_endpoint_id("fixture-z")
    finally:
        database.close()


def fingerprint(root):
    return hashlib.sha256((root / "pal.sqlite3").read_bytes()).digest()


@pytest.mark.parametrize("all_rows", [False, True])
def test_native_endpoint_inventory_json_and_table_match_pinned_legacy(tmp_path, all_rows):
    seed(tmp_path)
    db = tmp_path / "pal.sqlite3"
    before = fingerprint(tmp_path)
    flags = ["--all"] if all_rows else []
    db.chmod(0o400)
    try:
        result = invoke(tmp_path, *flags, "--json")
        table = invoke(tmp_path, *flags)
    finally:
        db.chmod(0o600)
    assert result.returncode == table.returncode == 0, (result.stderr, table.stderr)
    parsed = json.loads(result.stdout)
    assert parsed["active_endpoint_id"] == "fixture-z"
    assert [row["endpoint_id"] for row in parsed["items"]] == (
        ["fixture-disabled", "fixture-z", "other-a", "fixture-茶-model"] if all_rows else
        ["fixture-z", "other-a", "fixture-茶-model"])
    assert parsed["items"][0]["capabilities"]["catalog_extension"]["wide"] == 2**150 + 17
    assert sum(row["active"] for row in parsed["items"]) == 1
    assert "SYNTHETIC_NEVER_READ" not in result.stdout
    assert "credential_ref" not in result.stdout
    assert fingerprint(tmp_path) == before
    assert not (tmp_path / "secrets.json").exists()
    assert not (tmp_path / "packages").exists()
    prior_json, prior_table = legacy(tmp_path, *flags, "--json"), legacy(tmp_path, *flags)
    assert prior_json.returncode == prior_table.returncode == 0, (prior_json.stderr, prior_table.stderr)
    assert parsed == json.loads(prior_json.stdout)
    assert table.stdout == prior_table.stdout


def test_native_endpoint_inventory_empty_and_disabled_active(tmp_path):
    seed(tmp_path, empty=True)
    assert json.loads(invoke(tmp_path, "--json").stdout) == {"active_endpoint_id": None, "items": []}
    assert invoke(tmp_path).stdout == "No configured LLM endpoints.\n"
    seed(tmp_path)
    with sqlite3.connect(tmp_path / "pal.sqlite3") as connection:
        connection.execute("UPDATE pal_runtime_settings SET setting_value=' fixture-disabled ' WHERE setting_key='active_llm_endpoint_id'")
    normal = json.loads(invoke(tmp_path, "--json").stdout)
    assert normal["active_endpoint_id"] == "fixture-disabled"
    assert not any(row["active"] for row in normal["items"])
    complete = json.loads(invoke(tmp_path, "--json", "--all").stdout)
    assert complete["items"][0]["active"] is True


@pytest.mark.parametrize("case", ["missing_database", "missing_schema", "old_schema", "missing_identity_index", "missing_settings", "invalid_disabled", "pending_marker", "dangling_marker"])
def test_native_endpoint_inventory_refuses_without_partial_output_or_writes(tmp_path, case):
    db = tmp_path / "pal.sqlite3"
    if case == "missing_schema":
        with sqlite3.connect(db) as connection:
            connection.execute("CREATE TABLE unrelated(id INTEGER)")
    elif case != "missing_database":
        seed(tmp_path)
        if case == "old_schema":
            with sqlite3.connect(db) as connection:
                connection.executescript("CREATE TABLE old_rows AS SELECT * FROM llm_endpoints; DROP TABLE llm_endpoints; ALTER TABLE old_rows RENAME TO llm_endpoints;")
        elif case == "missing_identity_index":
            with sqlite3.connect(db) as connection:
                connection.execute("DROP INDEX llm_endpoints_provider_model_id")
        elif case == "missing_settings":
            with sqlite3.connect(db) as connection:
                connection.execute("DROP TABLE pal_runtime_settings")
        elif case == "invalid_disabled":
            with sqlite3.connect(db) as connection:
                connection.execute("UPDATE llm_endpoints SET thinking_levels_blob='[\"invalid\"]' WHERE enabled=0")
        elif case == "pending_marker":
            (tmp_path / "endpoint-id-migration.json").write_text('{"opaque":"private marker"}')
        else:
            (tmp_path / "endpoint-id-migration.json").symlink_to("missing-target")
    before = fingerprint(tmp_path) if db.exists() else None
    result = invoke(tmp_path, "--json")
    assert result.returncode == 2 and result.stdout == "", result
    assert "private marker" not in result.stderr and "SYNTHETIC_NEVER_READ" not in result.stderr
    assert (fingerprint(tmp_path) if db.exists() else None) == before
    assert not (tmp_path / "packages").exists()
    assert not (tmp_path / "secrets.json").exists()
    if case in {"pending_marker", "dangling_marker"}:
        assert "endpoint_migration" in result.stderr
    else:
        assert "database" in result.stderr or "inventory" in result.stderr
    if os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT") and case in {
            "old_schema", "missing_identity_index", "invalid_disabled", "pending_marker"}:
        previous = legacy(tmp_path, "--json")
        assert previous.returncode == 2 and previous.stdout == ""


def test_native_endpoint_inventory_can_read_while_legacy_owner_holds_runtime_lease(tmp_path):
    from pal.packages.process import runtime_lease

    seed(tmp_path)
    with runtime_lease(tmp_path):
        before = fingerprint(tmp_path)
        response = invoke(tmp_path, "--json")
        assert response.returncode == 0, response.stderr
        assert json.loads(response.stdout)["active_endpoint_id"] == "fixture-z"
        assert fingerprint(tmp_path) == before
