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

from collections.abc import Mapping
from dataclasses import dataclass
import json
from pathlib import Path
import sqlite3
from typing import Any

from pal.bunshin.llm_output_budget import with_role_output_budget
from pal.bunshin.role_model_front import Upstream, upstream_for
from pal.foundation.persistence import utc_now
from pal.llm.credentials import LLMCredentialResolver
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.repository import LLMEndpointRepository, RuntimeSettingRepository
from pal.llm.replay_compatibility import historical_endpoint_id
from pal.llm.secret_store import EncryptedFileSecretStore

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


class RoleModelRefused(RuntimeError):
    """The Manager has no model to issue a role with: no endpoint for the run, or no key for it."""


def role_endpoint(pack_metadata: Mapping[str, Any]) -> LLMEndpointSpec:
    """The endpoint a role's run uses, by the Manager's own rule (`llm_admission`).

    The assignment's preferred endpoint, else the active one; enabled; with the
    role's output budget in place of the endpoint's.
    """
    preferred = str(pack_metadata.get("preferred_endpoint_id") or "").strip()
    repository = LLMEndpointRepository()
    if preferred:
        preferred = historical_endpoint_id(preferred, repository.list_all())
        configured = repository.get(preferred)
    else:
        active = str(RuntimeSettingRepository().get_active_llm_endpoint_id() or "").strip()
        configured = repository.get(active) if active else None
    if configured is None or not configured.enabled:
        raise RoleModelRefused(f"LLM endpoint is unavailable: {preferred or 'the active one'}")
    return LLMEndpointSpec.from_value(with_role_output_budget(configured, pack_metadata.get("max_output_tokens")))


@dataclass(frozen=True)
class RoleModel:
    """A role's model for one run: the endpoint the Manager chose, and where the entry sends its traffic."""

    endpoint: LLMEndpointSpec
    upstream: Upstream


def issue_role_model(runtime_root: Path, pack_metadata: Mapping[str, Any]) -> RoleModel:
    """Choose the run's endpoint and resolve its key on the Manager side, as the portable proxy does.

    The key comes from the variable a `credential_ref` names, or from the
    runtime root's secret store. An endpoint with no key is refused here, not
    at the provider.
    """
    endpoint = role_endpoint(pack_metadata)
    key: str | None = None
    if endpoint.auth_kind == "api_key_ref":
        resolver = LLMCredentialResolver(secret_store=EncryptedFileSecretStore(Path(runtime_root) / "secrets.json"))
        key = resolver.resolve_api_key(endpoint)
        if not key:
            raise RoleModelRefused(f"no credential for endpoint {endpoint.endpoint_id!r}")
    try:
        return RoleModel(endpoint, upstream_for(endpoint, key))
    except ValueError as error:
        raise RoleModelRefused(str(error)) from error
