"""A role's model endpoint: the Manager's own, re-addressed to the entry."""
from __future__ import annotations

import json
import sqlite3
import subprocess

import pytest

from pal.bunshin.role_model_front import CREDENTIAL_CARRIERS, Upstream, upstream_for
from pal.bunshin.role_root import ACTIVE_ENDPOINT_SETTING, ENDPOINT_COLUMNS, JSON_COLUMNS, role_endpoint_row, write_role_endpoint
from pal.llm import native_model_invocation
from pal.llm.endpoint_spec import LLMEndpointSpec
from tests.isolated_demo.developer.test_native_bundle_deployment import DECLARATION, _build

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
