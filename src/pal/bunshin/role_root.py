"""What a role's private runtime root takes from the Manager's, for its model.

A role root is the common resident's own storage on a private directory. Its
endpoint is the Manager's, re-addressed: the base URL names the model entry
and the credential names the entry's token, so a role never holds a provider's
address or key. Everything else about the endpoint is the Manager's row, as
the native schema stores it.

This is the one piece of a role root settled so far. What else a role root
holds, and from where, is open (the cutover progress notes).
"""
from __future__ import annotations

import json
import sqlite3
from typing import Any

from pal.foundation.persistence import utc_now
from pal.llm.endpoint_spec import LLMEndpointSpec

# The columns of the native ``llm_endpoints`` table, in its DDL's order
# (experiments/native_core/bootstrap/storage_initialize.cpp).
ENDPOINT_COLUMNS = (
    "endpoint_id", "provider", "model_id", "display_name", "wire_shape", "transport", "base_url", "auth_kind", "credential_ref",
    "context_window", "max_output_tokens", "thinking_levels_blob", "default_thinking_level", "supports_tools", "supports_streaming",
    "supports_vision", "input_modalities_blob", "output_modalities_blob", "priority", "enabled", "capabilities_blob", "notes",
    "created_at", "updated_at",
)
JSON_COLUMNS = ("thinking_levels_blob", "input_modalities_blob", "output_modalities_blob", "capabilities_blob")
FLAG_COLUMNS = ("supports_tools", "supports_streaming", "supports_vision", "enabled")
ACTIVE_ENDPOINT_SETTING = "active_llm_endpoint_id"


def role_endpoint_row(endpoint: LLMEndpointSpec, *, base_url: str, credential_ref: str) -> dict[str, Any]:
    """The Manager's endpoint as a role's root stores it, by the native schema's columns.

    The role's credential is always an API key reference to the entry's token,
    in the carrier its shape's access uses. An endpoint the entry cannot relay,
    websocket or OAuth, has no row here.
    """
    if endpoint.transport != "http":
        raise ValueError(f"a role's endpoint is relayed over http, not {endpoint.transport!r}")
    if endpoint.auth_kind == "oauth":
        raise ValueError("a role's endpoint does not relay OAuth access")
    if not credential_ref.strip():
        raise ValueError("a role's endpoint needs the name of the variable holding the entry's token")
    row: dict[str, Any] = {
        **endpoint.to_payload(), "base_url": base_url, "auth_kind": "api_key_ref", "credential_ref": credential_ref,
    }
    for name in JSON_COLUMNS:
        row[name] = json.dumps(row[name], separators=(",", ":"), sort_keys=True)
    for name in FLAG_COLUMNS:
        row[name] = int(bool(row[name]))
    now = utc_now()
    row.update(created_at=now, updated_at=now)
    return {name: row.get(name) for name in ENDPOINT_COLUMNS}


def write_role_endpoint(connection: sqlite3.Connection, endpoint: LLMEndpointSpec, *, base_url: str, credential_ref: str) -> dict[str, Any]:
    """Store a role's endpoint row and make it the role's active endpoint."""
    row = role_endpoint_row(endpoint, base_url=base_url, credential_ref=credential_ref)
    columns = ", ".join(ENDPOINT_COLUMNS)
    connection.execute(f"INSERT INTO llm_endpoints({columns}) VALUES({', '.join('?' for _ in ENDPOINT_COLUMNS)})", tuple(row.values()))
    connection.execute("DELETE FROM pal_runtime_settings WHERE setting_key=?", (ACTIVE_ENDPOINT_SETTING,))
    connection.execute("INSERT INTO pal_runtime_settings VALUES(?,?,?)", (ACTIVE_ENDPOINT_SETTING, row["endpoint_id"], utc_now()))
    return row
