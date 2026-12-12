"""Read-only native authentication of the existing v8 checkpoint envelope."""
from __future__ import annotations

import json
import os
from pathlib import Path
import subprocess
import sys

import pytest

from pal.bunshin.checkpoint import (
    AgentSessionCheckpointError, AGENT_SESSION_CHECKPOINT_KEY_PURPOSE,
    open_agent_session_checkpoint, seal_agent_session_checkpoint,
)
from pal.bunshin.native_checkpoint import NativeRoleCheckpointOpener
from pal.bunshin.repository import BunshinRepository
from pal.foundation.encryption import EncryptedJsonEnvelopeCodec
from tests.test_bunshin_checkpoint import _private_checkpoint
from tests.native_role_guards import native_module  # noqa: F401


@pytest.fixture
def opener(native_module):
    if getattr(native_module, "ROLE_CHECKPOINT_AUTH_ENABLED", 0) != 6:
        pytest.skip("full role checkpoint validation image not supplied")
    return NativeRoleCheckpointOpener(native_module)


def test_native_role_checkpoint_opens_legacy_ciphertext_without_rewriting(tmp_path, opener):
    payload = _private_checkpoint()
    payload["coroutine_state"]["opaque_integer"] = 10**100
    payload["coroutine_state"]["unicode"] = "角色🌈"
    envelope = seal_agent_session_checkpoint(tmp_path, payload)
    key = tmp_path / "data/security/runtime_state.key"
    before = key.read_bytes(), key.stat().st_ino, key.stat().st_mtime_ns
    expected = open_agent_session_checkpoint(tmp_path, envelope)
    assert opener.open(tmp_path, envelope) == expected
    assert opener.open(tmp_path, envelope, read_only=True) == expected
    assert (key.read_bytes(), key.stat().st_ino, key.stat().st_mtime_ns) == before
    assert expected["coroutine_state"]["opaque_integer"] == 10**100


@pytest.mark.parametrize("field", ["logical_coroutine_id", "workflow_id", "stage_key", "sequence", "producer_fencing_token", "runtime_spec_hash"])
def test_native_role_checkpoint_rejects_mismatched_public_identity(tmp_path, opener, field):
    envelope = seal_agent_session_checkpoint(tmp_path, _private_checkpoint())
    envelope[field] = 2 if field in {"sequence", "producer_fencing_token"} else "different"
    with pytest.raises(AgentSessionCheckpointError, match=f"mismatched encrypted {field}"):
        opener.open(tmp_path, envelope)


def test_native_role_checkpoint_missing_key_does_not_create_one(tmp_path, opener):
    root = tmp_path / "original"
    envelope = seal_agent_session_checkpoint(root, _private_checkpoint())
    missing = tmp_path / "missing"
    missing.mkdir()
    with pytest.raises(AgentSessionCheckpointError, match="cannot be authenticated"):
        opener.open(missing, envelope)
    assert not (missing / "data/security/runtime_state.key").exists()


def test_native_role_checkpoint_refuses_ciphertext_tampering(tmp_path, opener):
    envelope = seal_agent_session_checkpoint(tmp_path, _private_checkpoint())
    token = envelope["ciphertext"]
    envelope["ciphertext"] = ("B" if token[0] == "A" else "A") + token[1:]
    with pytest.raises(AgentSessionCheckpointError, match="cannot be authenticated"):
        opener.open(tmp_path, envelope)


@pytest.mark.parametrize("field,reason", [
    ("coroutine_state", "contains no coroutine state"),
    ("runtime_snapshot", "contains no runtime snapshot"),
])
def test_native_role_checkpoint_checks_private_body(tmp_path, opener, field, reason):
    private = _private_checkpoint()
    envelope = seal_agent_session_checkpoint(tmp_path, private)
    private.pop(field)
    envelope["ciphertext"] = EncryptedJsonEnvelopeCodec(tmp_path, AGENT_SESSION_CHECKPOINT_KEY_PURPOSE).encrypt(private)
    with pytest.raises(AgentSessionCheckpointError, match=reason):
        opener.open(tmp_path, envelope)


def test_native_role_checkpoint_remains_subject_to_existing_snapshot_validation(tmp_path, opener):
    private = _private_checkpoint()
    envelope = seal_agent_session_checkpoint(tmp_path, private)
    private["runtime_snapshot"]["workflow_id"] = "different"
    envelope["ciphertext"] = EncryptedJsonEnvelopeCodec(tmp_path, AGENT_SESSION_CHECKPOINT_KEY_PURPOSE).encrypt(private)
    with pytest.raises(AgentSessionCheckpointError, match="runtime snapshot identity does not match coroutine workflow_id"):
        opener.open(tmp_path, envelope)


@pytest.mark.parametrize("field", ["logical_coroutine_id", "workflow_id", "stage_key", "sequence",
                                    "producer_fencing_token", "runtime_spec_hash"])
def test_native_releases_no_plaintext_for_mismatched_runtime_snapshot(tmp_path, native_module, opener, field):
    private = _private_checkpoint()
    envelope = seal_agent_session_checkpoint(tmp_path, private)
    private["runtime_snapshot"][field] = 2 if field in {"sequence", "producer_fencing_token"} else "different"
    envelope["ciphertext"] = EncryptedJsonEnvelopeCodec(tmp_path, AGENT_SESSION_CHECKPOINT_KEY_PURPOSE).encrypt(private)
    owner = native_module.RoleCheckpointAuthentication(6)
    assert owner.authenticate(str(tmp_path), json.dumps(envelope)) == (9, "", field)
    with pytest.raises(AgentSessionCheckpointError, match=f"runtime snapshot identity does not match coroutine {field}"):
        opener.open(tmp_path, envelope)


@pytest.mark.parametrize("field,value", [
    ("schema_version", "2"), ("schema_version", True), ("modules", []), ("extra", "not a schema field"),
    ("workflow_id", "\u2003"), ("runtime_spec_hash", None), ("sequence", -1),
    ("producer_fencing_token", 0), ("sequence", True), ("sequence", 1.0),
    ("producer_fencing_token", "1"), ("sequence", 1 << 64),
])
def test_native_rejects_invalid_runtime_snapshot_before_release(tmp_path, native_module, opener, field, value):
    private = _private_checkpoint()
    envelope = seal_agent_session_checkpoint(tmp_path, private)
    private["runtime_snapshot"][field] = value
    envelope["ciphertext"] = EncryptedJsonEnvelopeCodec(tmp_path, AGENT_SESSION_CHECKPOINT_KEY_PURPOSE).encrypt(private)
    code, plaintext, _ = native_module.RoleCheckpointAuthentication(6).authenticate(str(tmp_path), json.dumps(envelope))
    assert code == 8 and plaintext == ""
    with pytest.raises(AgentSessionCheckpointError, match="invalid runtime snapshot"):
        opener.open(tmp_path, envelope)


@pytest.mark.parametrize("field", ["schema_version", "modules", "logical_coroutine_id", "sequence"])
def test_native_rejects_missing_runtime_snapshot_header_fields(tmp_path, native_module, opener, field):
    private = _private_checkpoint()
    envelope = seal_agent_session_checkpoint(tmp_path, private)
    private["runtime_snapshot"].pop(field)
    envelope["ciphertext"] = EncryptedJsonEnvelopeCodec(tmp_path, AGENT_SESSION_CHECKPOINT_KEY_PURPOSE).encrypt(private)
    code, plaintext, _ = native_module.RoleCheckpointAuthentication(6).authenticate(str(tmp_path), json.dumps(envelope))
    assert code == 8 and plaintext == ""


def test_native_snapshot_shape_failure_takes_precedence_over_identity_difference(tmp_path, native_module, opener):
    private = _private_checkpoint()
    envelope = seal_agent_session_checkpoint(tmp_path, private)
    private["runtime_snapshot"]["logical_coroutine_id"] = "other"
    private["runtime_snapshot"]["producer_fencing_token"] = 0
    envelope["ciphertext"] = EncryptedJsonEnvelopeCodec(tmp_path, AGENT_SESSION_CHECKPOINT_KEY_PURPOSE).encrypt(private)
    assert native_module.RoleCheckpointAuthentication(6).authenticate(str(tmp_path), json.dumps(envelope)) == (
        8, "", "producer_fencing_token")

    private["runtime_snapshot"]["logical_coroutine_id"] = private["logical_coroutine_id"]
    private["runtime_snapshot"]["producer_fencing_token"] = private["producer_fencing_token"]
    private["runtime_snapshot"]["sequence"] = 0
    envelope["ciphertext"] = EncryptedJsonEnvelopeCodec(tmp_path, AGENT_SESSION_CHECKPOINT_KEY_PURPOSE).encrypt(private)
    assert native_module.RoleCheckpointAuthentication(6).authenticate(str(tmp_path), json.dumps(envelope)) == (
        9, "", "sequence")


def test_native_rejects_duplicate_runtime_snapshot_members_before_release(tmp_path, native_module, opener):
    from cryptography.fernet import Fernet

    private = _private_checkpoint()
    envelope = seal_agent_session_checkpoint(tmp_path, private)
    codec = EncryptedJsonEnvelopeCodec(tmp_path, AGENT_SESSION_CHECKPOINT_KEY_PURPOSE)
    raw = json.dumps(private).replace('"modules": {', '"modules": {}, "modules": {', 1)
    envelope["ciphertext"] = Fernet(codec._key()).encrypt(raw.encode()).decode("ascii")
    code, plaintext, _ = native_module.RoleCheckpointAuthentication(6).authenticate(str(tmp_path), json.dumps(envelope))
    assert code != 0 and plaintext == ""
    with pytest.raises(AgentSessionCheckpointError):
        opener.open(tmp_path, envelope)


def test_native_validated_snapshot_preserves_opaque_module_values_and_numeric_schema(tmp_path, native_module, opener):
    private = _private_checkpoint()
    private["runtime_snapshot"]["schema_version"] = 1
    private["runtime_snapshot"]["modules"]["memory"]["payload"]["wide"] = 10**100
    private["runtime_snapshot"]["modules"]["memory"]["payload"]["unicode"] = "记录🌈"
    envelope = seal_agent_session_checkpoint(tmp_path, private)
    expected = open_agent_session_checkpoint(tmp_path, envelope)
    assert opener.open(tmp_path, envelope) == expected
    code, plaintext, field = native_module.RoleCheckpointAuthentication(6).authenticate(str(tmp_path), json.dumps(envelope))
    assert code == 0 and field == "" and json.loads(plaintext) == expected


@pytest.mark.parametrize("field,value", [("schema_version", "7"), ("cipher", "unavailable"),
                                         ("metrics", []), ("sequence", True),
                                         ("producer_fencing_token", 1.0),
                                         ("extra", "unexpected"), ("ciphertext", "")])
def test_native_opener_owns_public_envelope_validation(tmp_path, native_module, opener, field, value):
    envelope = seal_agent_session_checkpoint(tmp_path, _private_checkpoint())
    envelope[field] = value
    code, plaintext, _ = native_module.RoleCheckpointAuthentication(6).authenticate(str(tmp_path), json.dumps(envelope))
    assert code == 2 and plaintext == ""
    with pytest.raises(AgentSessionCheckpointError, match="invalid public envelope"):
        opener.open(tmp_path, envelope)


def test_native_validation_version_fences_authentication_only_image(tmp_path, native_module, opener):
    envelope = seal_agent_session_checkpoint(tmp_path, _private_checkpoint())
    assert native_module.RoleCheckpointAuthentication(1).authenticate(str(tmp_path), json.dumps(envelope)) == (1, "", "")


def test_native_role_checkpoint_does_not_return_plaintext_on_failure(tmp_path, native_module, opener):
    owner = native_module.RoleCheckpointAuthentication(6)
    envelope = seal_agent_session_checkpoint(tmp_path, _private_checkpoint())
    envelope["metrics"]["opaque"] = 10**85
    code, private, _ = owner.authenticate(str(tmp_path), json.dumps(envelope))
    assert code == 0 and json.loads(private)["logical_coroutine_id"] == "session-1"
    envelope["sequence"] = True
    code, private, _ = owner.authenticate(str(tmp_path), json.dumps(envelope))
    assert code != 0 and private == ""
    code, private, _ = owner.authenticate(str(tmp_path), '{"schema_version":"8","schema_version":"8"}')
    assert code != 0 and private == ""


def test_native_authenticated_owner_is_preserved_in_repository_transaction(tmp_path, opener, monkeypatch):
    from pal.bunshin import checkpoint as legacy

    repo = BunshinRepository(tmp_path, checkpoint_opener=opener)
    repo.database.ensure_schema()
    envelope = seal_agent_session_checkpoint(tmp_path, _private_checkpoint())

    def forbidden(*args, **kwargs):
        pytest.fail("native-selected manager entered portable authentication")

    monkeypatch.setattr(legacy, "open_agent_session_checkpoint", forbidden)
    assert repo.role_sessions.checkpoint_opener is opener
    assert repo.role_maintenance.role_sessions.checkpoint_opener is opener
    with repo.transaction() as stores:
        assert stores.role_attempts.role_sessions.checkpoint_opener is opener
        assert stores.role_attempts.role_sessions.checkpoint_opener.open(tmp_path, envelope)["sequence"] == 1


def test_independent_legacy_v8_checkpoint_matches_native(tmp_path, opener):
    root = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not root:
        pytest.skip("independent legacy checkout not supplied")
    root = Path(root)
    assert subprocess.check_output(["git", "-C", str(root), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    assert not subprocess.check_output(["git", "-C", str(root), "status", "--porcelain", "--", "src"], text=True).strip()
    code = """
import json,sys
from pal.bunshin.checkpoint import seal_agent_session_checkpoint,open_agent_session_checkpoint
payload=json.load(sys.stdin)
envelope=seal_agent_session_checkpoint(sys.argv[1],payload)
print(json.dumps({"public":envelope,"private":open_agent_session_checkpoint(sys.argv[1],envelope)}))
"""
    result = subprocess.run([sys.executable, "-c", code, str(tmp_path)], cwd=root, text=True,
        input=json.dumps(_private_checkpoint()), capture_output=True, check=True, env={**os.environ, "PYTHONPATH": str(root / "src")})
    expected = json.loads(result.stdout)
    assert opener.open(tmp_path, expected["public"]) == expected["private"]


def test_native_checkpoint_direct_authenticator_matches_bridge(tmp_path, opener):
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build:
        pytest.skip("direct native build not supplied")
    binary = Path(build) / "native_role_checkpoint_auth_driver"
    envelope = seal_agent_session_checkpoint(tmp_path, _private_checkpoint())
    args = [str(binary), str(tmp_path)]
    if os.environ.get("PAL_NATIVE_ROLE_AUTH_MEMCHECK") == "1":
        args = ["valgrind", "--leak-check=full", "--show-leak-kinds=all",
                "--errors-for-leak-kinds=definite,indirect,possible", "--error-exitcode=99", *args]
    result = subprocess.run(args, text=True, input=json.dumps(envelope), capture_output=True, check=True)
    receipt = json.loads(result.stdout)
    assert receipt["code"] == 0
    assert json.loads(receipt["plaintext"]) == opener.open(tmp_path, envelope)
    envelope["workflow_id"] = "other"
    rejected = subprocess.run(args, text=True, input=json.dumps(envelope), capture_output=True, check=True)
    failure = json.loads(rejected.stdout)
    assert failure == {"code": 4, "plaintext": "", "field": "workflow_id"}
    private = _private_checkpoint()
    envelope = seal_agent_session_checkpoint(tmp_path, private)
    private["runtime_snapshot"]["workflow_id"] = "different"
    envelope["ciphertext"] = EncryptedJsonEnvelopeCodec(tmp_path, AGENT_SESSION_CHECKPOINT_KEY_PURPOSE).encrypt(private)
    rejected = subprocess.run(args, text=True, input=json.dumps(envelope), capture_output=True, check=True)
    assert json.loads(rejected.stdout) == {"code": 9, "plaintext": "", "field": "workflow_id"}
    private["runtime_snapshot"]["modules"] = []
    envelope["ciphertext"] = EncryptedJsonEnvelopeCodec(tmp_path, AGENT_SESSION_CHECKPOINT_KEY_PURPOSE).encrypt(private)
    rejected = subprocess.run(args, text=True, input=json.dumps(envelope), capture_output=True, check=True)
    assert json.loads(rejected.stdout) == {"code": 8, "plaintext": "", "field": ""}


def test_actual_manager_binds_native_authenticator_without_starting_a_role(tmp_path, native_module, opener, monkeypatch):
    from pal.bunshin import checkpoint as legacy
    from pal.bunshin.manager import BunshinManager

    # This tests only cold dependency composition. No model, role, tool
    # invocation or remote execution authority is opened.
    monkeypatch.setattr("pal.bunshin.native_guards.load_role_guards", lambda: native_module)
    manager = BunshinManager(tmp_path, native_model_service=True)
    selected = manager.workflow_service.repository.role_sessions.checkpoint_opener
    assert isinstance(selected, NativeRoleCheckpointOpener)
    assert manager.workflow_service.repository.role_maintenance.role_sessions.checkpoint_opener is selected
    envelope = seal_agent_session_checkpoint(tmp_path, _private_checkpoint())

    def forbidden(*args, **kwargs):
        pytest.fail("manager used the portable authentication owner")

    monkeypatch.setattr(legacy, "open_agent_session_checkpoint", forbidden)
    monkeypatch.setattr(legacy, "normalize_agent_session_checkpoint", forbidden)
    monkeypatch.setattr(legacy, "validate_opened_checkpoint", forbidden)
    from pal.bunshin import native_checkpoint as facade
    monkeypatch.setattr(facade, "normalize_agent_session_checkpoint", forbidden, raising=False)
    monkeypatch.setattr(facade, "validate_opened_checkpoint", forbidden, raising=False)
    assert selected.open(tmp_path, envelope)["logical_coroutine_id"] == "session-1"


@pytest.mark.parametrize("old_image", [0, 1, 2, 3, 4, 5])
def test_manager_refuses_missing_or_old_authentication_abi_before_catalogue_bootstrap(tmp_path, monkeypatch, old_image):
    from types import SimpleNamespace
    from pal.bunshin.manager import BunshinManager, BunshinCatalogService

    def forbidden(*args):
        pytest.fail("authentication-only constructor entered before validation ABI admission")
    module = SimpleNamespace(ROLE_CHECKPOINT_AUTH_ENABLED=old_image, RoleCheckpointAuthentication=forbidden) if old_image else object()
    monkeypatch.setattr("pal.bunshin.native_guards.load_role_guards", lambda: module)
    monkeypatch.setattr(BunshinCatalogService, "bootstrap", lambda *args: pytest.fail("bootstrap entered before ABI admission"))
    with pytest.raises(RuntimeError, match="native role checkpoint authentication unavailable"):
        BunshinManager(tmp_path, native_model_service=True)
    assert not list(tmp_path.iterdir())


def test_native_authenticated_plaintext_rejects_ambiguous_duplicate_identity(tmp_path, opener):
    from cryptography.fernet import Fernet

    payload = _private_checkpoint()
    envelope = seal_agent_session_checkpoint(tmp_path, payload)
    codec = EncryptedJsonEnvelopeCodec(tmp_path, AGENT_SESSION_CHECKPOINT_KEY_PURPOSE)
    raw = json.dumps(payload, ensure_ascii=False)
    raw = raw.replace('"sequence": 1', '"sequence": 1, "sequence": 1', 1)
    envelope["ciphertext"] = Fernet(codec._key()).encrypt(raw.encode()).decode("ascii")
    with pytest.raises(AgentSessionCheckpointError, match="cannot be authenticated"):
        opener.open(tmp_path, envelope)

@pytest.mark.parametrize("failure", ["cipher", "snapshot"])
def test_actual_manager_storage_refuses_unauthenticated_checkpoint_before_publication(opener, monkeypatch, failure):
    from shutil import rmtree
    from pal.bunshin import checkpoint as legacy
    from tests.test_bunshin_role_protocol import BunshinRoleProtocolTests
    from tests.test_bunshin_checkpoint_lifecycle import checkpoint

    fixture = BunshinRoleProtocolTests()
    fixture.setUp()
    try:
        repo = BunshinRepository(fixture.runtime_root, checkpoint_opener=opener)
        envelope = checkpoint(fixture)
        if failure == "cipher":
            original = envelope["ciphertext"]
            envelope["ciphertext"] = ("B" if original[0] == "A" else "A") + original[1:]
            reason = "cannot be authenticated"
        else:
            codec = EncryptedJsonEnvelopeCodec(fixture.runtime_root, AGENT_SESSION_CHECKPOINT_KEY_PURPOSE)
            private = codec.decrypt(envelope["ciphertext"])
            private["runtime_snapshot"]["workflow_id"] = "other-workflow"
            envelope["ciphertext"] = codec.encrypt(private)
            reason = "runtime snapshot identity does not match coroutine workflow_id"
        store = legacy.LogicalCoroutineCheckpointStore(fixture.runtime_root)
        before = repo.role_sessions.read_role_session("session-router")

        def forbidden(*args, **kwargs):
            pytest.fail("native-selected storage entered the portable authentication owner")

        monkeypatch.setattr(legacy, "open_agent_session_checkpoint", forbidden)
        monkeypatch.setattr(legacy, "normalize_agent_session_checkpoint", forbidden)
        with pytest.raises(AgentSessionCheckpointError, match=reason):
            with repo.database.write_connection() as connection:
                repo.role_sessions.publish_role_session_checkpoint_locked(
                    connection, session_id="session-router", fencing_token=1, checkpoint=envelope,
                )
        assert repo.role_sessions.read_role_session("session-router") == before
        assert not store.current_path("session-router").exists()
    finally:
        rmtree(fixture.runtime_root)


def test_native_public_admission_is_keyless_and_returns_no_plaintext(tmp_path, native_module, opener):
    origin = tmp_path / "origin"
    detached = tmp_path / "detached"
    envelope = seal_agent_session_checkpoint(origin, _private_checkpoint())
    envelope["metrics"]["wide"] = 10**1000
    raw = json.dumps(envelope, ensure_ascii=False)
    owner = native_module.RoleCheckpointAuthentication(6)
    assert owner.admit_public(raw) == (0, "", "")
    assert opener.decode(raw) == envelope and opener.normalize(envelope) == envelope
    assert native_module.RoleCheckpointAuthentication(2).admit_public(raw) == (1, "", "")
    # Header admission is not proof of the ciphertext: the detached
    # runtime has no key, and the authenticated opener must still refuse.
    with pytest.raises(AgentSessionCheckpointError, match="cannot be authenticated"):
        opener.open(detached, envelope, read_only=True)
    assert not detached.exists()


@pytest.mark.parametrize("storage", ["file", "sqlite"])
@pytest.mark.parametrize("case", ["valid", "duplicate", "nested-duplicate", "coerced-sequence"])
def test_selected_native_store_admits_original_public_record(opener, monkeypatch, storage, case):
    from pal.bunshin import checkpoint as legacy
    from tests.test_bunshin_role_protocol import BunshinRoleProtocolTests
    from tests.test_bunshin_checkpoint_lifecycle import checkpoint

    fixture = BunshinRoleProtocolTests()
    fixture.setUp()
    try:
        repo = BunshinRepository(fixture.runtime_root, checkpoint_opener=opener)
        envelope = checkpoint(fixture)
        envelope["metrics"]["opaque"] = 10**1000
        raw = json.dumps(envelope)
        if case == "duplicate":
            raw = raw.replace('"sequence": 1', '"sequence": 1, "sequence": 1', 1)
        elif case == "nested-duplicate":
            raw = raw.replace('"llm_round_count": 0', '"llm_round_count": 0, "llm_round_count": 0', 1)
        elif case == "coerced-sequence":
            raw = raw.replace('"sequence": 1', '"sequence": true', 1)

        store = legacy.LogicalCoroutineCheckpointStore(fixture.runtime_root, repo.checkpoint_opener)
        target = store.current_path("session-router")
        if storage == "file":
            target.parent.mkdir(parents=True)
            target.write_text(raw)
        else:
            with repo.database.write_connection() as connection:
                connection.execute("INSERT INTO bunshin_role_checkpoint_heads VALUES (?,?)", ("session-router", raw))

        def forbidden(*args, **kwargs):
            pytest.fail("Native selected store entered the portable public validator")

        monkeypatch.setattr(legacy, "normalize_agent_session_checkpoint", forbidden)
        monkeypatch.setattr(legacy, "open_agent_session_checkpoint", forbidden)
        before = repo.role_sessions.read_role_session("session-router")
        if case == "valid":
            assert store.read("session-router") == envelope
            with repo.database.read_connection() as connection:
                assert store.read_locked(connection, "session-router") == envelope
        else:
            with pytest.raises(AgentSessionCheckpointError, match="invalid public envelope"):
                store.read("session-router")
            with repo.database.read_connection() as connection:
                with pytest.raises(AgentSessionCheckpointError, match="invalid public envelope"):
                    store.read_locked(connection, "session-router")
        if storage == "file":
            assert target.read_text() == raw
        else:
            with repo.database.read_connection() as connection:
                assert connection.execute("SELECT envelope_json FROM bunshin_role_checkpoint_heads WHERE session_id=?", ("session-router",)).fetchone()[0] == raw
        assert repo.role_sessions.read_role_session("session-router") == before
    finally:
        from shutil import rmtree
        rmtree(fixture.runtime_root)


def test_actual_selected_manager_checkpoint_storage_uses_public_owner(opener, monkeypatch):
    from pal.bunshin import checkpoint as legacy
    from tests.test_bunshin_role_protocol import BunshinRoleProtocolTests
    from tests.test_bunshin_checkpoint_lifecycle import checkpoint

    fixture = BunshinRoleProtocolTests()
    fixture.setUp()
    try:
        repo = BunshinRepository(fixture.runtime_root, checkpoint_opener=opener)
        first = checkpoint(fixture)
        envelope = checkpoint(fixture, sequence=2)

        def forbidden(*args, **kwargs):
            pytest.fail("Native selected Manager entered the portable checkpoint codec")

        monkeypatch.setattr(legacy, "normalize_agent_session_checkpoint", forbidden)
        monkeypatch.setattr(legacy, "open_agent_session_checkpoint", forbidden)
        monkeypatch.setattr(legacy.LogicalCoroutineCheckpointStore, "_write_envelope", forbidden)
        old_read = Path.read_text
        def scoped_read(path, *args, **kwargs):
            if path.name == "current.json":
                pytest.fail("Native selected Manager entered the portable current-file reader")
            return old_read(path, *args, **kwargs)
        monkeypatch.setattr(Path, "read_text", scoped_read)
        with repo.database.write_connection() as connection:
            assert repo.role_sessions.publish_role_session_checkpoint_locked(
                connection, session_id="session-router", fencing_token=1, checkpoint=first,
            ) == first
        store = legacy.LogicalCoroutineCheckpointStore(fixture.runtime_root, repo.checkpoint_opener)
        assert store.read("session-router") == first
        from pal.bunshin.semantic_orchestration.role_checkpoints import RoleCheckpoints
        incoming = fixture.runtime_root / "private-checkpoint.json"
        raw = json.dumps(envelope)
        invalid = raw.replace('"sequence": 2', '"sequence": 2, "sequence": 2', 1)
        incoming.write_text(invalid)
        owner = RoleCheckpoints(fixture.artifacts, None, repo, fixture.runtime_root)
        with pytest.raises(RuntimeError, match="invalid envelope"):
            owner.publish_agent_session_checkpoint("session-router", 1, incoming)
        assert incoming.read_text() == invalid and store.read("session-router") == first
        incoming.write_text(raw)
        assert owner.publish_agent_session_checkpoint("session-router", 1, incoming) == envelope
        assert not incoming.exists() and store.read("session-router") == envelope
        with repo.database.write_connection() as connection:
            assert repo.role_sessions.publish_role_session_checkpoint_locked(
                connection, session_id="session-router", fencing_token=1, checkpoint=envelope,
            ) == envelope
        assert store.read("session-router") == envelope
        assert store.current_path("session-router").is_file()
        assert repo.role_sessions.read_role_session("session-router")["status"] == "active"
    finally:
        from shutil import rmtree
        rmtree(fixture.runtime_root)


def test_guard_conversion_rejection_preserves_proxy_identity(native_module):
    guard = native_module.RoleCheckpointAuthentication
    for version in (-1, 2**64, "6", None):
        with pytest.raises(TypeError):
            guard(version)
    with pytest.raises(TypeError):
        guard(version=6)
    owner = guard.__new__(guard)
    with pytest.raises(RuntimeError):
        owner.admit_public("data")
    with pytest.raises(TypeError):
        owner.__init__(-1)
    owner.__init__(0)
    with pytest.raises(RuntimeError):
        owner.__init__(6)
    for args in ((), ("one", "two"), (None,), ("bad\ud800",)):
        with pytest.raises(TypeError):
            owner.admit_public(*args)
    assert owner.admit_public("a\0b") == (1, "", "")
