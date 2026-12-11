"""A role's model endpoint: the Manager's own, re-addressed to the entry."""
from __future__ import annotations

import json
import shutil
import sqlite3
import subprocess
import tempfile
from pathlib import Path

import pytest

from pal.bunshin.paths import RESIDENT_CONTROL_SOCKET, SOCKET_ADDRESS_LIMIT, cleanup_role_runtime, role_runtime_root
from pal.bunshin.role_model_front import CREDENTIAL_CARRIERS, Upstream, upstream_for
from pal.bunshin.role_root import (
    ACTIVE_ENDPOINT_SETTING, ENDPOINT_COLUMNS, JSON_COLUMNS, RoleModelRefused, issue_role_model, role_endpoint_row, write_role_endpoint,
)
from pal.foundation import PalV2Database
from pal.llm import native_model_invocation
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
from pal.llm.repository import LLMEndpointRepository, RuntimeSettingRepository
from pal.llm.secret_store import EncryptedFileSecretStore, SecretRef
from tests.isolated_demo.developer.test_native_bundle_deployment import DECLARATION, _build
from tests.test_native_endpoint_catalog import fixture_endpoint

WIRE_SHAPES = ("openai_completion", "openai_response", "anthropic_messages", "gemini_interactions")


def _spec(wire_shape: str = "openai_completion", **overrides) -> LLMEndpointSpec:
    """One of the Manager's endpoints, as its repository validates it."""
    return LLMEndpointSpec.from_value({
        "endpoint_id": f"fixture-{wire_shape}", "provider": "fixture", "model_id": wire_shape, "display_name": None,
        "wire_shape": wire_shape, "transport": "http", "base_url": "https://provider.invalid/v1",
        "auth_kind": "api_key_ref", "credential_ref": "FIXTURE_PROVIDER_KEY",
        "context_window": 4096, "max_output_tokens": 64, "thinking_levels_blob": ["off", "low", "high"], "default_thinking_level": "off",
        "supports_tools": True, "supports_streaming": False, "supports_vision": False,
        "input_modalities_blob": ["text"], "output_modalities_blob": ["text"], "priority": 0, "enabled": True,
        "capabilities_blob": DECLARATION, "notes": None, **overrides,
    })


def test_the_row_is_the_managers_endpoint_readdressed_to_the_entry():
    spec = _spec("anthropic_messages")
    row = role_endpoint_row(spec, base_url="http://pal-model-entry", credential_ref="PAL_ROLE_MODEL_TOKEN")
    assert tuple(row) == ENDPOINT_COLUMNS
    assert (row["base_url"], row["auth_kind"], row["credential_ref"]) == ("http://pal-model-entry", "api_key_ref", "PAL_ROLE_MODEL_TOKEN")
    # Everything else is the Manager's row, in the native schema's own types.
    assert (row["endpoint_id"], row["provider"], row["model_id"], row["wire_shape"], row["transport"]) == (
        "fixture-anthropic_messages", "fixture", "anthropic_messages", "anthropic_messages", "http",
    )
    assert (row["supports_tools"], row["supports_streaming"], row["supports_vision"], row["enabled"]) == (1, 0, 0, 1)
    assert json.loads(row["thinking_levels_blob"]) == ["off", "low", "high"] and json.loads(row["capabilities_blob"]) == DECLARATION
    assert all(isinstance(row[name], str) for name in JSON_COLUMNS) and row["created_at"] == row["updated_at"] and row["created_at"]
    assert spec.base_url == "https://provider.invalid/v1" and spec.credential_ref == "FIXTURE_PROVIDER_KEY"


@pytest.mark.parametrize("wire_shape", WIRE_SHAPES)
def test_every_wire_shape_has_its_row(wire_shape):
    row = role_endpoint_row(_spec(wire_shape), base_url="http://127.0.0.1:1", credential_ref="TOKEN")
    assert row["wire_shape"] == wire_shape and row["endpoint_id"] == f"fixture-{wire_shape}"


def test_an_endpoint_the_entry_cannot_relay_has_no_row():
    with pytest.raises(ValueError, match="not 'websocket'"):
        role_endpoint_row(_spec("openai_response", transport="websocket", base_url="wss://provider.invalid/v1"), base_url="http://x", credential_ref="T")
    with pytest.raises(ValueError, match="OAuth"):
        role_endpoint_row(_spec(auth_kind="oauth", credential_ref="pal.oauth:account"), base_url="http://x", credential_ref="T")
    with pytest.raises(ValueError, match="holding the entry's token"):
        role_endpoint_row(_spec(), base_url="http://x", credential_ref="  ")


def test_a_local_provider_keeps_its_access_and_needs_the_entry_token():
    row = role_endpoint_row(_spec(auth_kind="local_provider_auth", credential_ref=""), base_url="http://x", credential_ref="TOKEN")
    assert row["auth_kind"] == "api_key_ref" and row["credential_ref"] == "TOKEN"


def test_the_upstream_is_the_endpoint_with_its_key_where_its_access_puts_it():
    bearer = upstream_for(_spec("openai_completion"), "the managers key")
    assert bearer == Upstream("https://provider.invalid/v1", {"Authorization": "Bearer the managers key"}, 3900.0)
    assert upstream_for(_spec("anthropic_messages"), "the managers key").headers == {"x-api-key": "the managers key"}
    assert upstream_for(_spec("gemini_interactions"), "the managers key", timeout_seconds=30.0) == Upstream(
        "https://provider.invalid/v1", {"x-goog-api-key": "the managers key"}, 30.0,
    )
    local = upstream_for(_spec(auth_kind="local_provider_auth", credential_ref=""), None)
    assert local.headers == {}
    with pytest.raises(ValueError, match="no credential"):
        upstream_for(_spec(), None)
    with pytest.raises(ValueError, match="not 'websocket'"):
        upstream_for(_spec("openai_response", transport="websocket", base_url="wss://provider.invalid/v1"), "key")
    with pytest.raises(ValueError, match="OAuth"):
        upstream_for(_spec(auth_kind="oauth", credential_ref="pal.oauth:account"), "token")


def test_the_carriers_are_the_binding_policys_own_tables():
    # One table in the native binding policy, one in the Python model service: this one is neither's drift.
    assert dict(CREDENTIAL_CARRIERS) == dict(native_model_invocation._AUTH)  # noqa: SLF001 - the guard reads the private table on purpose


def test_the_native_schema_takes_the_row_and_makes_it_active(tmp_path):
    root = tmp_path / "role-root"
    root.mkdir(mode=0o700)
    completed = subprocess.run([str(_build() / "pal-native"), "init-storage", "--runtime-root", str(root)], capture_output=True, text=True, timeout=60)
    assert completed.returncode == 0, (completed.stdout, completed.stderr)
    spec = _spec("openai_response")
    with sqlite3.connect(root / "pal.sqlite3") as connection:
        stored_columns = tuple(name for _cid, name, *_rest in connection.execute("PRAGMA table_info(llm_endpoints)"))
        # The schema the resident creates is the one this module writes, column for column.
        assert stored_columns == ENDPOINT_COLUMNS
        row = write_role_endpoint(connection, spec, base_url="http://127.0.0.1:1", credential_ref="PAL_ROLE_MODEL_TOKEN")
        stored = dict(zip(stored_columns, connection.execute("SELECT * FROM llm_endpoints").fetchone()))
        setting = connection.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key=?", (ACTIVE_ENDPOINT_SETTING,)).fetchone()
    assert stored == row and setting == ("fixture-openai_response",)
    assert isinstance(stored["supports_tools"], int) and isinstance(stored["capabilities_blob"], str)


@pytest.fixture
def manager(tmp_path):
    """The Manager's own tables, on a private runtime root."""
    database = PalV2Database(tmp_path / "manager.sqlite3")
    database.initialize((LLMEndpointModel, PalRuntimeSettingModel))
    try:
        yield tmp_path
    finally:
        database.close()


def _manager_endpoints() -> None:
    repository = LLMEndpointRepository()
    fixture_endpoint(repository, "preferred", priority=1, capabilities_blob=DECLARATION)
    active = fixture_endpoint(repository, "active", priority=0, capabilities_blob=DECLARATION)
    fixture_endpoint(repository, "retired", priority=2, enabled=False)
    RuntimeSettingRepository().set_active_llm_endpoint_id(active.endpoint_id)


def test_the_run_takes_the_assignments_endpoint_with_its_key(manager, monkeypatch):
    monkeypatch.delenv("FIXTURE_KEY", raising=False)
    _manager_endpoints()
    EncryptedFileSecretStore(manager / "secrets.json").set_secret(SecretRef("FIXTURE_KEY"), "the managers key")
    issued = issue_role_model(manager, {"preferred_endpoint_id": "openai-preferred", "max_output_tokens": 32})
    # The Manager's rule: the assignment's endpoint, with the role's output budget in place of the endpoint's.
    assert issued.endpoint.endpoint_id == "openai-preferred" and issued.endpoint.max_output_tokens == 32
    assert issued.upstream == Upstream("https://example.invalid/v1", {"Authorization": "Bearer the managers key"}, 3900.0)


def test_without_a_preference_the_active_endpoint_is_issued_with_the_key_its_reference_names(manager, monkeypatch):
    _manager_endpoints()
    # A credential_ref names a variable first, as the resident's own access reads it; the store is behind it.
    monkeypatch.setenv("FIXTURE_KEY", "from the variable")
    issued = issue_role_model(manager, {})
    assert issued.endpoint.endpoint_id == "openai-active" and issued.upstream.headers == {"Authorization": "Bearer from the variable"}


def test_a_run_with_no_model_is_refused_on_the_manager_side(manager, monkeypatch):
    monkeypatch.delenv("FIXTURE_KEY", raising=False)
    _manager_endpoints()
    with pytest.raises(RoleModelRefused, match="unavailable: openai-nobody"):
        issue_role_model(manager, {"preferred_endpoint_id": "openai-nobody"})
    with pytest.raises(RoleModelRefused, match="unavailable: openai-retired"):
        issue_role_model(manager, {"preferred_endpoint_id": "openai-retired"})
    with pytest.raises(RoleModelRefused, match="no credential for endpoint 'openai-active'"):
        issue_role_model(manager, {})


def test_an_issued_model_readdresses_into_a_role_root_without_the_providers_address_or_key(manager, monkeypatch):
    monkeypatch.setenv("FIXTURE_KEY", "the managers key")
    _manager_endpoints()
    issued = issue_role_model(manager, {"preferred_endpoint_id": "openai-preferred"})
    row = role_endpoint_row(issued.endpoint, base_url="http://pal-model-entry", credential_ref="PAL_ROLE_MODEL_TOKEN")
    assert (row["base_url"], row["credential_ref"], row["model_id"]) == ("http://pal-model-entry", "PAL_ROLE_MODEL_TOKEN", "preferred")
    stored = json.dumps(row)
    assert "example.invalid" not in stored and "FIXTURE_KEY" not in stored and "the managers key" not in stored


def test_a_roles_root_is_per_session_under_the_runtime_spool():
    # A short base, as an installed runtime root is: a socket address holds 107 bytes.
    manager = Path(tempfile.mkdtemp(prefix="pal-rr-"))
    try:
        root = role_runtime_root(manager, "inv_228d70bb62b0abcd")
        assert root == manager / "data" / "bunshin" / "runtime" / "role-roots" / "run_228d70bb62b0abcd"
        # A later attempt of the session starts on the same root; another session has its own.
        assert role_runtime_root(manager, "inv_228d70bb62b0abcd") == root
        assert role_runtime_root(manager, "inv_other") != root
        # The resident's own control socket, the longest one it binds, fits under it.
        assert len(str(root / RESIDENT_CONTROL_SOCKET).encode("utf-8")) + 1 <= SOCKET_ADDRESS_LIMIT
        # Resolving the path places nothing: the root is built when an attempt needs it.
        assert not root.exists()
    finally:
        shutil.rmtree(manager)


def test_a_runtime_root_too_long_for_the_residents_sockets_is_refused_by_name(tmp_path):
    long_root = tmp_path / ("x" * 80)
    with pytest.raises(ValueError, match="cannot hold the resident's sockets"):
        role_runtime_root(long_root, "inv_228d70bb62b0abcd")
    # Nothing was placed elsewhere, and the session's cleanup does not fail on a root never built.
    assert not long_root.exists()
    assert cleanup_role_runtime(long_root, invocation_id="inv_228d70bb62b0abcd") == ()
