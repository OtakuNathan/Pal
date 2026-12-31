"""What a role's private runtime root takes from the Manager's.

A role root is the common resident's own storage on a private directory: the
resident that runs the role starts on it, and everything it reads at start and
during its turn is there. `build_role_root` writes it for one attempt of a role
session, taking from the Manager what the portable worker's role takes through
its read-only view of the shared runtime root:

- native storage, made by the resident's own `init-storage` the first time the
  session's root is built and kept after that: the resident's history and
  checkpoint for the session live there;
- the endpoint: the Manager's, re-addressed to the model entry, so a role never
  holds a provider's address or key; and the setting the portable role starts
  with, unless the isolated reviewer has a local reasoning policy;
- the channel the Manager drives the role on;
- the Manager's `config.toml`, for the tables a turn reads;
- the tool providers the role mounts;
- the tables a role only reads, copied from the Manager's storage whole, schema
  and rows, as they are when the attempt starts.
"""
from __future__ import annotations

from collections.abc import Mapping, Sequence
from contextlib import closing
from dataclasses import dataclass
import json
import math
import os
from pathlib import Path
import re
import shutil
import socket
import sqlite3
import stat
import subprocess
import tomllib
from typing import Any

from pal.bunshin.ipc import MODEL_ENTRY_SOCKET_ENV, ROLE_MODEL_TOKEN_ENV
from pal.bunshin.llm_output_budget import with_role_output_budget
from pal.bunshin.paths import RESIDENT_CONTROL_SOCKET, role_runtime_root
from pal.bunshin.role_model_front import SOCKET_HOST, Upstream, upstream_for
from pal.foundation.persistence import utc_now
from pal.llm.cache_capabilities import public_policy_origin
from pal.llm.credentials import LLMCredentialResolver
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.repository import THINK_LEVEL_SETTING_PREFIX, LLMEndpointRepository, RuntimeSettingRepository
from pal.llm.replay_compatibility import historical_endpoint_id
from pal.llm.secret_store import EncryptedFileSecretStore
from pal.skill.models import SkillModel

# The columns of the native ``llm_endpoints`` table, in its DDL's order
# (src/bootstrap/storage_initialize.cpp).
ENDPOINT_COLUMNS = (
    "endpoint_id", "provider", "model_id", "display_name", "wire_shape", "transport", "base_url", "auth_kind", "credential_ref",
    "context_window", "max_output_tokens", "thinking_levels_blob", "default_thinking_level", "supports_tools", "supports_streaming",
    "supports_vision", "input_modalities_blob", "output_modalities_blob", "priority", "enabled", "capabilities_blob", "notes",
    "created_at", "updated_at",
)
JSON_COLUMNS = ("thinking_levels_blob", "input_modalities_blob", "output_modalities_blob", "capabilities_blob")
FLAG_COLUMNS = ("supports_tools", "supports_streaming", "supports_vision", "enabled")
ACTIVE_ENDPOINT_SETTING = "active_llm_endpoint_id"

# The columns of the native ``channel_endpoints`` table, in its DDL's order
# (src/channel/endpoint_configuration.hpp).
CHANNEL_COLUMNS = (
    "endpoint_id", "channel_kind", "binding_key", "enabled", "max_message_chars", "preferred_parse_mode", "segment_by_default",
    "preserve_code_blocks", "supports_typing", "supports_receipt_marker", "supports_message_edit", "binding_metadata", "send_policy_blob",
    "created_at", "updated_at", "detached_at",
)
# The one channel a role's root knows: the Manager's, on a socket in the root that the resident binds at start.
ROLE_CHANNEL_ENDPOINT = "role"
ROLE_CHANNEL_KIND = "socket"
# Every resident owns the recovery socket under its own private runtime root.
ROLE_CHANNEL_SOCKET = "pal.sock"
_PREVIOUS_ROLE_CHANNEL_SOCKET = "role.sock"

# The model entry listens on a socket in the root: the one address a sandboxed role can dial.
MODEL_ENTRY_SOCKET = "model-entry.sock"
# How the resident is told where that socket is, and the variable a role's endpoint names
# for its credential. All the second ever holds: the entry's token.
ROLE_MODEL_TOKEN = ROLE_MODEL_TOKEN_ENV

# What a role's turn reads from the Manager's config.toml. The rest of that file is the host's own.
TURN_CONFIG_SECTIONS = ("read", "budget", "stagnation", "llm")

# The tables a role reads and never writes back, each named by the module that owns it.
# peewee's metaclass gives a model its `_meta`; its base class declares none for the type checker.
BORROWED_TABLES: tuple[str, ...] = (SkillModel._meta.table_name,)  # type: ignore[attr-defined]

_BARE_KEY = re.compile(r"[A-Za-z0-9_-]+")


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


class RoleRootRefused(RuntimeError):
    """The Manager cannot build the role's root: its storage, or something already in the place of one of its sockets."""


class RoleRootBusy(RuntimeError):
    """The session's earlier role resident is still serving on its root."""


def role_endpoint(pack_metadata: Mapping[str, Any]) -> LLMEndpointSpec:
    """Resolve the endpoint and output budget when issuing a role root.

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
    thinking: str = ""


def accept_model_catalogue(state: Path) -> None:
    """Replace only the attachment's local, keyless view of the host grant."""
    directory = os.environ.get("PAL_TASK_MODELS")
    projection = (json.loads((Path(directory) / "access.json").read_text())
                  if directory else {"rows": [], "settings": {}})
    with closing(sqlite3.connect(state / "pal.sqlite3")) as db, db:
        db.execute("DELETE FROM llm_endpoints")
        db.execute("DELETE FROM pal_runtime_settings WHERE setting_key=? OR substr(setting_key,1,?)=?",
                   (ACTIVE_ENDPOINT_SETTING, len(THINK_LEVEL_SETTING_PREFIX), THINK_LEVEL_SETTING_PREFIX))
        for item in projection["rows"]:
            endpoint = LLMEndpointSpec.from_value(item["endpoint"])
            # The Manager validates upstream policy. Its only connection is
            # the grant socket, even when the policy uses a public origin.
            policy_url = public_policy_origin(endpoint.base_url) or f"http://{SOCKET_HOST}"
            values = role_endpoint_row(endpoint, base_url=policy_url, credential_ref="PAL_ROLE_ACCESS")
            columns = ", ".join(ENDPOINT_COLUMNS)
            db.execute(f"INSERT INTO llm_endpoints({columns}) VALUES({', '.join('?' for _ in values)})", tuple(values.values()))
        for name, value in projection["settings"].items():
            if name != ACTIVE_ENDPOINT_SETTING and not name.startswith(THINK_LEVEL_SETTING_PREFIX):
                raise RoleModelRefused("Unexpected model setting")
            db.execute("INSERT INTO pal_runtime_settings VALUES(?,?,?)", (name, value, utc_now()))


def issue_role_model(runtime_root: Path, pack_metadata: Mapping[str, Any]) -> RoleModel:
    """Choose the run's endpoint and resolve its key on the Manager side, as the portable proxy does.

    The key comes from the variable a `credential_ref` names, or from the
    runtime root's secret store. An endpoint with no key is refused here, not
    at the provider.
    """
    endpoint = role_endpoint(pack_metadata)
    thinking = ""
    if pack_metadata.get("skill_review"):
        thinking = next((x for x in ("low", "off", "minimal", "none") if x in endpoint.thinking_levels_blob), "")
        if not thinking:
            raise RoleModelRefused("Skill review requires a low or disabled reasoning level")
    if directory := os.environ.get("PAL_TASK_MODELS"):
        rows = json.loads((Path(directory) / "access.json").read_text())["rows"]
        for item in rows:
            if item["endpoint"]["endpoint_id"] == endpoint.endpoint_id:
                if (not re.fullmatch(r"m[0-9]+\.sock", item["socket"])
                        or item["endpoint"]["model_id"] != endpoint.model_id
                        or item["endpoint"]["wire_shape"] != endpoint.wire_shape
                        or item["endpoint"]["base_url"] != endpoint.base_url):
                    raise RoleModelRefused("Role grant no longer matches the selected model")
                return RoleModel(endpoint, Upstream(f"http://{SOCKET_HOST}", {"Authorization": "Bearer " + item["token"]},
                                                    socket_path=Path(directory) / item["socket"]), thinking)
        raise RoleModelRefused("Model outside the task grant")
    if endpoint.credential_ref == "PAL_ROLE_ACCESS":
        raise RoleModelRefused("Model grant directory unavailable")
    key: str | None = None
    if endpoint.auth_kind == "api_key_ref":
        resolver = LLMCredentialResolver(secret_store=EncryptedFileSecretStore(Path(runtime_root) / "secrets.json"))
        key = resolver.resolve_api_key(endpoint)
        if not key:
            raise RoleModelRefused(f"no credential for endpoint {endpoint.endpoint_id!r}")
    try:
        return RoleModel(endpoint, upstream_for(endpoint, key), thinking)
    except ValueError as error:
        raise RoleModelRefused(str(error)) from error


@dataclass(frozen=True)
class RoleRoot:
    """A role session's private runtime root, as built for its latest attempt."""

    path: Path

    @property
    def database(self) -> Path:
        return self.path / "pal.sqlite3"

    @property
    def channel_socket(self) -> Path:
        """The channel the Manager submits on; the resident binds it when it starts."""
        return self.path / ROLE_CHANNEL_SOCKET

    @property
    def entry_socket(self) -> Path:
        """Where the Manager's model entry listens for this role."""
        return self.path / MODEL_ENTRY_SOCKET

    @property
    def entry_url(self) -> str:
        """What the role's endpoint names as its base_url: the entry's origin, on that socket."""
        return f"http://{SOCKET_HOST}"

    def environment(self, token: str) -> dict[str, str]:
        """What the role's process needs for its model: the entry's token, and the socket it is reached on."""
        if not token:
            raise ValueError("a role's environment needs the entry's token")
        return {ROLE_MODEL_TOKEN: token, MODEL_ENTRY_SOCKET_ENV: str(self.entry_socket)}


def build_role_root(
    runtime_root: Path,
    invocation_id: str,
    model: RoleModel,
    *,
    native_binary: Path,
    manager_database: Path,
    tool_providers: Sequence[str] = (),
    role_skills: list[list[str]] | None = None,
) -> RoleRoot:
    """Build the root a role session's resident starts on, for one attempt.

    The first attempt of a session makes the root with the resident's own
    `init-storage`. A later attempt builds on the same root, where the
    resident's history and checkpoint for the session are, and rewrites only
    what each attempt brings: the model as issued for this run, the channel,
    the config, the providers, and the borrowed tables as the Manager has them
    now. No socket of an earlier attempt outlives the build, and a resident
    still serving on the root is refused.
    """
    root = RoleRoot(role_runtime_root(runtime_root, invocation_id))
    root.path.mkdir(mode=0o700, parents=True, exist_ok=True)
    if not root.database.is_file():
        try:
            _initialize(native_binary, root.path)
        except BaseException:
            # A half-made root is none for the next attempt: this build made it, this build removes it.
            shutil.rmtree(root.path, ignore_errors=True)
            raise
    for path in (root.path / RESIDENT_CONTROL_SOCKET, root.path / _PREVIOUS_ROLE_CHANNEL_SOCKET, root.channel_socket, root.entry_socket):
        _retire_socket(path)
    with closing(sqlite3.connect(root.database)) as connection:
        connection.execute("BEGIN IMMEDIATE")
        try:
            # A role's catalogue is the one endpoint the Manager issued it.
            connection.execute("DELETE FROM llm_endpoints")
            write_role_endpoint(connection, model.endpoint, base_url=root.entry_url, credential_ref=ROLE_MODEL_TOKEN)
            _write_think_level(connection, model.endpoint.endpoint_id, model.thinking)
            _write_channel(connection, root.channel_socket)
            _borrow_tables(connection, manager_database, BORROWED_TABLES)
            if role_skills is not None:
                from pal.skill.role_view import install_view
                install_view(connection, role_skills)
            connection.commit()
        except BaseException:
            connection.rollback()
            raise
    _write_turn_config(root.path / "config.toml", Path(runtime_root) / "config.toml")
    _write_tool_providers(root.path, tool_providers)
    return root


def _initialize(native_binary: Path, root: Path) -> None:
    """Make the resident's storage on a new root, with the resident's own initializer."""
    completed = subprocess.run(
        [str(native_binary), "init-storage", "--runtime-root", str(root)], capture_output=True, text=True, timeout=120,
    )
    if completed.returncode != 0:
        detail = completed.stderr.strip() or completed.stdout.strip()
        raise RoleRootRefused(f"the resident's init-storage refused the role's root ({completed.returncode}): {detail}")


def _retire_socket(path: Path) -> None:
    """Remove the socket an earlier attempt left behind, or refuse what is still served or is no socket."""
    try:
        status = path.lstat()
    except FileNotFoundError:
        return
    if not stat.S_ISSOCK(status.st_mode):
        raise RoleRootRefused(f"{path} is not a socket, and is left alone")
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as probe:
        try:
            probe.connect(str(path))
        except ConnectionRefusedError:
            path.unlink()
            return
    raise RoleRootBusy(f"the session's earlier role resident still serves on {path}")


def _write_think_level(connection: sqlite3.Connection, endpoint_id: str, override: str = "") -> None:
    """Apply a role-local override without changing the Manager setting."""
    level = override or RuntimeSettingRepository().get_think_level(endpoint_id)
    connection.execute("DELETE FROM pal_runtime_settings WHERE setting_key GLOB ?", (f"{THINK_LEVEL_SETTING_PREFIX}*",))
    if level:
        connection.execute(
            "INSERT INTO pal_runtime_settings VALUES(?,?,?)", (f"{THINK_LEVEL_SETTING_PREFIX}{endpoint_id}", level, utc_now()),
        )


def _write_channel(connection: sqlite3.Connection, socket_path: Path) -> None:
    """The role's one channel endpoint: the Manager's channel, bound to the root's socket."""
    now = utc_now()
    connection.execute("DELETE FROM channel_endpoints")
    connection.execute(
        f"INSERT INTO channel_endpoints({', '.join(CHANNEL_COLUMNS)}) VALUES({', '.join('?' for _ in CHANNEL_COLUMNS)})",
        (ROLE_CHANNEL_ENDPOINT, ROLE_CHANNEL_KIND, str(socket_path), 1, None, None, 0, 1, 0, 0, 0, "{}", "{}", now, now, None),
    )


def _quoted(name: str) -> str:
    return '"' + name.replace('"', '""') + '"'


def _borrow_tables(connection: sqlite3.Connection, manager_database: Path, tables: Sequence[str]) -> None:
    """Replace the role's copies of the tables it only reads with the Manager's, by schema and rows.

    The schema comes with the rows, from the Manager's own storage, so the
    module that owns a table stays the one that defines it. A table the
    Manager no longer has is not lent.
    """
    try:
        reader = sqlite3.connect(f"file:{manager_database.resolve()}?mode=ro", uri=True)
    except sqlite3.Error as error:
        raise RoleRootRefused(f"the Manager's storage cannot be read for the role: {error}") from error
    with closing(reader):
        reader.execute("BEGIN")
        for table in tables:
            statements = [row[0] for row in reader.execute("SELECT sql FROM sqlite_master WHERE sql IS NOT NULL AND tbl_name=?", (table,))]
            connection.execute(f"DROP TABLE IF EXISTS {_quoted(table)}")
            if not statements:
                continue
            rows = reader.execute(f"SELECT * FROM {_quoted(table)}").fetchall()
            for statement in statements:
                connection.execute(statement)
            if rows:
                connection.executemany(f"INSERT INTO {_quoted(table)} VALUES({', '.join('?' for _ in rows[0])})", rows)
        reader.commit()


def _value(value: object) -> str:
    if isinstance(value, bool):
        return "true" if value else "false"
    if isinstance(value, int):
        return str(value)
    if isinstance(value, float):
        if math.isnan(value):
            return "nan"
        return "inf" if value == math.inf else "-inf" if value == -math.inf else repr(value)
    if isinstance(value, str):
        return json.dumps(value)
    if isinstance(value, list):
        return "[" + ", ".join(_value(item) for item in value) + "]"
    raise ValueError(f"a role's turn config has no place for a {type(value).__name__}")


def _turn_config(manager_config: Path) -> str | None:
    """The Manager's config.toml as a role's turn reads it, or None when there is nothing to carry."""
    try:
        document = tomllib.loads(manager_config.read_text(encoding="utf-8"))
    except FileNotFoundError:
        return None
    except (UnicodeDecodeError, tomllib.TOMLDecodeError):
        # As the Manager's own loader reads a file it cannot parse: nothing, and the resident's defaults.
        return None
    tables = {section: document[section] for section in TURN_CONFIG_SECTIONS if section in document}
    if not any(tables.values()):
        return None
    lines: list[str] = []
    for section, values in tables.items():
        if not values:
            continue
        lines.append(f"[{section}]")
        for name, item in values.items():
            key = name if _BARE_KEY.fullmatch(name) else json.dumps(name)
            lines.append(f"{key} = {_value(item)}")
        lines.append("")
    text = "\n".join(lines)
    # What was written reads back as what was meant, value for value: repr, since a NaN is never equal to itself.
    if repr(tomllib.loads(text)) != repr(tables):
        raise ValueError("the role's turn config does not read back as the Manager's")
    return text


def _write(path: Path, text: str) -> None:
    temporary = path.with_name(f".{path.name}.tmp")
    temporary.write_text(text, encoding="utf-8")
    temporary.replace(path)


def _write_turn_config(path: Path, manager_config: Path) -> None:
    text = _turn_config(manager_config)
    if text is None:
        path.unlink(missing_ok=True)
    else:
        _write(path, text)


def _write_tool_providers(root: Path, modules: Sequence[str]) -> None:
    path = root / "config" / "native_tool_providers.json"
    if not modules:
        path.unlink(missing_ok=True)
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    adapters = {
        "pal.execution.native_tools": "workspace",
        "pal.plugins_builtin.skill.native_tools": "skill",
        "pal.bunshin.native_tools": "workflow",
    }
    if not set(modules).issubset(adapters) or len(set(modules)) != len(modules):
        raise RoleRootRefused("Unrecognized or duplicate role adapter")
    _write(path, json.dumps({"protocol": "pal.sidecar.v1", "providers": {},
                             "role": [adapters[name] for name in modules]}) + "\n")
