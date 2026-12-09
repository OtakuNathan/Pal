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
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def opener(native_module):
    if getattr(native_module, "ROLE_CHECKPOINT_AUTH_ENABLED", 0) != 1:
        pytest.skip("full role checkpoint authentication image not supplied")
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


def test_native_role_checkpoint_does_not_return_plaintext_on_failure(tmp_path, native_module, opener):
    owner = native_module.RoleCheckpointAuthentication(1)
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


def test_actual_manager_binds_native_authenticator_without_starting_a_role(tmp_path, native_module, opener, monkeypatch):
    from pal.bunshin import checkpoint as legacy
    from pal.bunshin.manager import BunshinManager
    from pal.bunshin.llm_semantic_proxy import NativeSemanticBroker

    # This tests only cold dependency composition. No model, role, tool
    # invocation or remote execution authority is opened.
    monkeypatch.setattr("pal.core.native_backend.load_native_extension", lambda: native_module)
    monkeypatch.setattr(NativeSemanticBroker, "from_runtime_root", classmethod(lambda cls, *args, **kwargs: object()))
    manager = BunshinManager(tmp_path, native_model_service=True)
    selected = manager.workflow_service.repository.role_sessions.checkpoint_opener
    assert isinstance(selected, NativeRoleCheckpointOpener)
    assert manager.workflow_service.repository.role_maintenance.role_sessions.checkpoint_opener is selected
    envelope = seal_agent_session_checkpoint(tmp_path, _private_checkpoint())

    def forbidden(*args, **kwargs):
        pytest.fail("manager used the portable authentication owner")

    monkeypatch.setattr(legacy, "open_agent_session_checkpoint", forbidden)
    assert selected.open(tmp_path, envelope)["logical_coroutine_id"] == "session-1"


def test_manager_refuses_missing_authentication_abi_before_catalogue_bootstrap(tmp_path, monkeypatch):
    from pal.bunshin.manager import BunshinManager, BunshinCatalogService

    monkeypatch.setattr("pal.core.native_backend.load_native_extension", lambda: object())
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

def test_actual_manager_storage_refuses_unauthenticated_checkpoint_before_publication(opener, monkeypatch):
    from shutil import rmtree
    from pal.bunshin import checkpoint as legacy
    from tests.test_bunshin_role_protocol import BunshinRoleProtocolTests
    from tests.test_bunshin_checkpoint_lifecycle import checkpoint

    fixture = BunshinRoleProtocolTests()
    fixture.setUp()
    try:
        repo = BunshinRepository(fixture.runtime_root, checkpoint_opener=opener)
        envelope = checkpoint(fixture)
        original = envelope["ciphertext"]
        envelope["ciphertext"] = ("B" if original[0] == "A" else "A") + original[1:]
        store = legacy.LogicalCoroutineCheckpointStore(fixture.runtime_root)
        before = repo.role_sessions.read_role_session("session-router")

        def forbidden(*args, **kwargs):
            pytest.fail("native-selected storage entered the portable authentication owner")

        monkeypatch.setattr(legacy, "open_agent_session_checkpoint", forbidden)
        with pytest.raises(AgentSessionCheckpointError, match="cannot be authenticated"):
            with repo.database.write_connection() as connection:
                repo.role_sessions.publish_role_session_checkpoint_locked(
                    connection, session_id="session-router", fencing_token=1, checkpoint=envelope,
                )
        assert repo.role_sessions.read_role_session("session-router") == before
        assert not store.current_path("session-router").exists()
    finally:
        rmtree(fixture.runtime_root)
