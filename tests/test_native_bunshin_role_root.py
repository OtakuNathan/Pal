"""A role's model endpoint: the Manager's own, re-addressed to the entry."""
from __future__ import annotations

from contextlib import closing
import json
import shutil
import socket
import sqlite3
import subprocess
import tempfile
import tomllib
from pathlib import Path
from typing import Any

import pytest

from pal.bunshin import role_root
from pal.bunshin.paths import RESIDENT_CONTROL_SOCKET, SOCKET_ADDRESS_LIMIT, cleanup_role_runtime, role_runtime_root
from pal.bunshin.role_model_front import CREDENTIAL_CARRIERS, ModelFront, Upstream, upstream_for
from pal.bunshin.role_root import (
    ACTIVE_ENDPOINT_SETTING, ENDPOINT_COLUMNS, JSON_COLUMNS, MODEL_ENTRY_SOCKET_ENV, ROLE_MODEL_TOKEN, RoleModel, RoleModelRefused, RoleRoot,
    RoleRootBusy, RoleRootRefused, build_role_root, issue_role_model, role_endpoint_row, write_role_endpoint,
)
from pal.foundation import PalV2Database
from pal.llm import native_model_invocation
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
from pal.llm.repository import LLMEndpointRepository, RuntimeSettingRepository
from pal.llm.secret_store import EncryptedFileSecretStore, SecretRef
from pal.skill.contracts import SkillDescriptor
from pal.skill.models import SkillModel
from pal.skill.repository import SkillRepository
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
    manager = Path(tempfile.mkdtemp(prefix="pal-rr-", dir="/tmp"))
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


SESSION = "inv_228d70bb62b0abcd"
SKILL_PROVIDER = "pal.plugins_builtin.skill.native_tools"


@pytest.fixture
def manager_root():
    """The Manager's own runtime root, short enough to hold a role's resident: its storage, its skills table."""
    root = Path(tempfile.mkdtemp(prefix="pal-mgr-", dir="/tmp"))
    database = PalV2Database(root / "pal.sqlite3")
    database.initialize((LLMEndpointModel, PalRuntimeSettingModel, SkillModel))
    try:
        yield root
    finally:
        database.close()
        shutil.rmtree(root)


def _issued(manager_root, monkeypatch, **pack) -> RoleModel:
    monkeypatch.setenv("FIXTURE_KEY", "the managers key")
    _manager_endpoints()
    EncryptedFileSecretStore(manager_root / "secrets.json").set_secret(SecretRef("FIXTURE_KEY"), "the managers key")
    return issue_role_model(manager_root, {"preferred_endpoint_id": "openai-preferred", **pack})


def _root_for(manager_root, model, **options) -> RoleRoot:
    return build_role_root(
        manager_root, SESSION, model, native_binary=_build() / "pal-native", manager_database=manager_root / "pal.sqlite3", **options,
    )


def _rows(database: Path, statement: str, *parameters: object) -> list[tuple[Any, ...]]:
    with closing(sqlite3.connect(database)) as connection:
        return connection.execute(statement, parameters).fetchall()


def _schema(database: Path, table: str) -> list[str]:
    return sorted(row[0] for row in _rows(database, "SELECT sql FROM sqlite_master WHERE tbl_name=? AND sql IS NOT NULL", table))


def test_a_built_root_is_the_residents_own_storage_with_the_issued_model_and_the_managers_channel(manager_root, monkeypatch):
    issued = _issued(manager_root, monkeypatch)
    RuntimeSettingRepository().set_think_level("openai-preferred", "high")
    SkillRepository().upsert_skill(SkillDescriptor(
        skill_id="deploy-checks", module_id="plugin", title="Deploy checks", summary="Run the deploy checks before a release.",
        manual_text="Run the deploy checks, then read every result.", activation_terms=("deploy", "release"),
    ))
    root = _root_for(manager_root, issued, tool_providers=(SKILL_PROVIDER,))

    assert root.path == manager_root / "data" / "bunshin" / "runtime" / "role-roots" / "run_228d70bb62b0abcd"
    # The model the Manager issued this run, re-addressed: the entry's origin, the entry's token, and nothing else in the catalogue.
    assert _rows(root.database, "SELECT endpoint_id, model_id, base_url, credential_ref, max_output_tokens FROM llm_endpoints") == [
        ("openai-preferred", "preferred", root.entry_url, "PAL_ROLE_MODEL_TOKEN", issued.endpoint.max_output_tokens),
    ]
    # The settings the portable role starts with: the active endpoint, and the Manager's thinking level for it.
    assert dict(_rows(root.database, "SELECT setting_key, setting_value FROM pal_runtime_settings")) == {
        "active_llm_endpoint_id": "openai-preferred", "think_level:openai-preferred": "high",
    }
    assert root.channel_socket == root.path / "pal.sock"
    assert _rows(root.database, "SELECT endpoint_id, channel_kind, binding_key, enabled FROM channel_endpoints") == [("role", "socket", str(root.channel_socket), 1)]
    # The borrowed table is the plugin's own, schema and rows, as the Manager has it.
    assert _rows(root.database, "SELECT skill_id, title, manual_text FROM behavior_skills") == [
        ("deploy-checks", "Deploy checks", "Run the deploy checks, then read every result."),
    ]
    assert _schema(root.database, "behavior_skills") == _schema(manager_root / "pal.sqlite3", "behavior_skills")
    assert json.loads((root.path / "config" / "native_tool_providers.json").read_text(encoding="utf-8")) == {"protocol": "pal.sidecar.v1", "providers": {}, "role": ["skill"]}
    # The resident's own storage made the root: its identity tables are there.
    assert _rows(root.database, "SELECT COUNT(*) FROM pal_personas WHERE persona_id IS NOT NULL")[0][0] >= 1
    # No provider address or key anywhere the role can read: not its storage, its config, or its providers.
    for path in sorted(item for item in root.path.rglob("*") if item.is_file()):
        content = path.read_bytes()
        assert b"example.invalid" not in content and b"the managers key" not in content and b"FIXTURE_KEY" not in content, path


def test_a_table_the_manager_does_not_have_is_not_lent(monkeypatch):
    # A Manager whose storage has no skills table lends none: the role's root has none either, and the build passes.
    manager = Path(tempfile.mkdtemp(prefix="pal-mgr-", dir="/tmp"))
    database = PalV2Database(manager / "pal.sqlite3")
    database.initialize((LLMEndpointModel, PalRuntimeSettingModel))
    try:
        root = _root_for(manager, _issued(manager, monkeypatch), tool_providers=(SKILL_PROVIDER,))
        assert _rows(root.database, "SELECT name FROM sqlite_master WHERE name='behavior_skills'") == []
        assert not (manager / "config.toml").exists() and not (root.path / "config.toml").exists()
    finally:
        database.close()
        shutil.rmtree(manager)


def test_a_later_attempt_builds_on_the_same_root_and_no_socket_of_the_earlier_one_outlives_it(manager_root, monkeypatch):
    issued = _issued(manager_root, monkeypatch)
    SkillRepository().upsert_skill(SkillDescriptor(skill_id="deploy-checks", module_id="plugin", title="Deploy checks", summary="", manual_text="Run the deploy checks."))
    made: list[Path] = []
    initialize = role_root._initialize
    monkeypatch.setattr(role_root, "_initialize", lambda binary, root: (made.append(root), initialize(binary, root))[1])

    first = _root_for(manager_root, issued)

    # What an earlier attempt leaves when its resident was killed: the resident's own files, and its sockets.
    kept = first.path / "data" / "resident-kept"
    kept.parent.mkdir(parents=True, exist_ok=True)
    kept.write_text("history", encoding="utf-8")
    stale = (first.path / RESIDENT_CONTROL_SOCKET, first.channel_socket, first.entry_socket)
    for path in stale:
        path.parent.mkdir(parents=True, exist_ok=True)
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as left:
            left.bind(str(path))
    # The Manager moved on between the attempts: its skills, and its thinking level for the endpoint.
    SkillRepository().upsert_skill(SkillDescriptor(skill_id="release-notes", module_id="plugin", title="Release notes", summary="", manual_text="Write them."))
    RuntimeSettingRepository().set_think_level("openai-preferred", "low")

    second = _root_for(manager_root, issued)

    # The same root, its storage not made again, and what the resident kept still there.
    assert second == first and made == [first.path]
    assert kept.read_text(encoding="utf-8") == "history"
    assert not any(path.exists() for path in stale)
    assert [row[0] for row in _rows(second.database, "SELECT skill_id FROM behavior_skills ORDER BY skill_id")] == ["deploy-checks", "release-notes"]
    assert dict(_rows(second.database, "SELECT setting_key, setting_value FROM pal_runtime_settings")) == {
        "active_llm_endpoint_id": "openai-preferred", "think_level:openai-preferred": "low",
    }


@pytest.mark.parametrize("channel_name", ["pal.sock", "role.sock"])
def test_a_root_still_served_by_the_sessions_earlier_resident_is_refused(manager_root, monkeypatch, channel_name):
    model = _issued(manager_root, monkeypatch)
    root = _root_for(manager_root, model)
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as serving:
        channel = root.path / channel_name
        serving.bind(str(channel))
        serving.listen(1)
        with pytest.raises(RoleRootBusy, match="earlier role resident still serves on"):
            _root_for(manager_root, model)
    # Its socket left behind is stale now: the same build retires it and passes.
    assert _root_for(manager_root, model) == root and not channel.exists()


def test_a_failed_probe_without_connection_refusal_leaves_the_socket_alone(tmp_path, monkeypatch):
    path = tmp_path / "pal.sock"
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as listener:
        listener.bind(str(path))
        listener.listen(1)

        def denied(self, address):
            raise PermissionError("probe denied")

        monkeypatch.setattr(socket.socket, "connect", denied)
        with pytest.raises(PermissionError, match="probe denied"):
            role_root._retire_socket(path)
        assert path.is_socket()


def test_a_file_in_the_place_of_a_socket_is_left_alone(manager_root, monkeypatch):
    model = _issued(manager_root, monkeypatch)
    root = _root_for(manager_root, model)
    root.entry_socket.write_text("not a socket", encoding="utf-8")
    with pytest.raises(RoleRootRefused, match="is not a socket, and is left alone"):
        _root_for(manager_root, model)
    assert root.entry_socket.read_text(encoding="utf-8") == "not a socket"


def test_a_root_the_residents_initializer_refuses_is_not_left_for_the_next_attempt(manager_root, monkeypatch, tmp_path):
    fake = tmp_path / "pal-native"
    fake.write_text("#!/bin/sh\necho 'refused by the initializer' >&2\nexit 3\n", encoding="utf-8")
    fake.chmod(0o755)
    with pytest.raises(RoleRootRefused, match=r"init-storage refused the role's root \(3\): refused by the initializer"):
        build_role_root(manager_root, SESSION, _issued(manager_root, monkeypatch), native_binary=fake, manager_database=manager_root / "pal.sqlite3")
    assert not role_runtime_root(manager_root, SESSION).exists()


def test_the_turn_config_is_the_managers_for_the_tables_a_turn_reads(manager_root, monkeypatch):
    (manager_root / "config.toml").write_text(
        "# the host's own file\n"
        "[budget]\ncontext_margin_min = 16  # tight\nfallback_max_output_tokens = 64\nchars_per_token = 3.5\n"
        "[stagnation]\nrepeat_threshold = 3\n"
        '[llm]\nrequest_timeout_seconds = 3.0\nwait_status_seconds = [120.0, 300.0]\nverbose_key = "a \\"quoted\\" \\\\ path, a tab\\tand a \\u00e9"\n'
        "[memory]\nembedding_ollama_local_base_url = \"http://127.0.0.1:11434\"\n"
        "[memory.dreaming]\nenabled = true\ncron = \"0 3 * * *\"\n"
        "[channel.telegram]\ntoken = \"the host's own\"\n",
        encoding="utf-8",
    )
    root = _root_for(manager_root, _issued(manager_root, monkeypatch))

    text = (root.path / "config.toml").read_text(encoding="utf-8")
    assert tomllib.loads(text) == {
        "budget": {"context_margin_min": 16, "fallback_max_output_tokens": 64, "chars_per_token": 3.5},
        "stagnation": {"repeat_threshold": 3},
        "llm": {"request_timeout_seconds": 3.0, "wait_status_seconds": [120.0, 300.0], "verbose_key": 'a "quoted" \\ path, a tab\tand a é'},
    }
    # The host's own tables, and its comments, are not the role's.
    assert tomllib.loads(text).keys() == {"budget", "stagnation", "llm"}
    assert "[memory" not in text and "telegram" not in text and "#" not in text

    # Nothing a turn reads, a file the Manager's own loader cannot parse, or no file: the role has none, the resident's defaults.
    for content in ("[memory]\nkeep_recent_tool_messages = 6\n", "[llm\n", None):
        if content is None:
            (manager_root / "config.toml").unlink()
        else:
            (manager_root / "config.toml").write_text(content, encoding="utf-8")
        assert not _root_for(manager_root, _issued(manager_root, monkeypatch)).path.joinpath("config.toml").exists()


def test_the_roles_environment_names_the_entrys_token_and_its_socket():
    # macOS limits AF_UNIX addresses to 104 bytes; keep the temporary root short.
    with tempfile.TemporaryDirectory(prefix="pal-rr-", dir="/tmp") as temp_dir:
        root_dir = Path(temp_dir)
        root = RoleRoot(root_dir)
        assert root.environment("the entry's token") == {ROLE_MODEL_TOKEN: "the entry's token", MODEL_ENTRY_SOCKET_ENV: str(root_dir / "model-entry.sock")}
        with pytest.raises(ValueError, match="needs the entry's token"):
            root.environment("")
        # The origin the entry reports on that socket is the one the role's endpoint names.
        front = ModelFront(Upstream("http://127.0.0.1:1/v1"), socket_path=root.entry_socket)
        try:
            assert front.url == root.entry_url == "http://pal-model-entry"
        finally:
            front.close()


def test_a_manager_storage_that_cannot_be_read_refuses_the_root(manager_root, monkeypatch):
    with pytest.raises(RoleRootRefused, match="the Manager's storage cannot be read for the role"):
        build_role_root(
            manager_root, SESSION, _issued(manager_root, monkeypatch),
            native_binary=_build() / "pal-native", manager_database=manager_root / "nowhere.sqlite3",
        )
