"""Replay can be seeded only from the exact selected encrypted role safe point."""
from copy import deepcopy
import hashlib
import json

import pytest

from pal.bunshin.checkpoint import seal_agent_session_checkpoint
from tests.legacy_host.role.llm_proxy import LLMProxyError
from tests.legacy_host.role.llm_replay_authority import selected_checkpoint_replays
from pal.llm.ir import LLMMessageIR, MessageRole, ReplayEnvelope, TextPartIR, WireShape
from pal.llm.serde import message_to_payload
from pal.memory.persistence.contracts import RuntimeSnapshotIdentity, RUNTIME_SNAPSHOT_SCHEMA_VERSION
from tests.test_native_live_bridge import native_module  # noqa: F401
from tests.test_native_role_checkpoint_file import direct_driver  # noqa: F401


@pytest.fixture
def selected(tmp_path):
    identity = RuntimeSnapshotIdentity("session", "workflow", "stage", 2, 7, "fixture")
    assistant = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("accepted"),), message_id="reply",
        replay=ReplayEnvelope(WireShape.OPENAI_RESPONSE, "endpoint", "model",
                              {"output": [{"type": "message", "role": "assistant", "content": [{"type": "output_text", "text": "accepted"}]}]}))
    user = LLMMessageIR(MessageRole.USER, (TextPartIR("question"),), message_id="user")
    snapshot = {"schema_version": RUNTIME_SNAPSHOT_SCHEMA_VERSION, **identity.to_dict(),
                "modules": {"memory": {"schema_version": "6", "payload": {"l1_turns": [
                    {"turn_id": "turn", "state": "settled", "messages": [message_to_payload(user), message_to_payload(assistant)]}
                ]}}}}
    envelope = seal_agent_session_checkpoint(tmp_path, {**identity.to_dict(), "coroutine_state": {},
                                                         "runtime_snapshot": snapshot})
    path = tmp_path / "selected.json"
    raw = json.dumps(envelope, sort_keys=True).encode()
    path.write_bytes(raw)
    pack = {"agent_session": {"session_id": "session", "workflow_id": "workflow", "stage_key": "stage",
        "fencing_token": 1, "continuation_input_path": str(path), "continuation_input_sha256": hashlib.sha256(raw).hexdigest()}}
    # Fence numbers can be from different assignment resources. The exact
    # selected checkpoint digest and logical role identity own restoration.
    return path, pack, assistant


def test_exact_selected_checkpoint_replay(selected, tmp_path):
    _, pack, assistant = selected
    assert selected_checkpoint_replays(tmp_path, "session", pack) == (assistant,)
    assert selected_checkpoint_replays(tmp_path, "new", {}) == ()


@pytest.mark.parametrize("field,value", [
    ("session_id", "other"),
    ("workflow_id", "other"),
    ("stage_key", "other"),
    ("fencing_token", 0),
    ("continuation_input_sha256", ""),
    ("continuation_input_sha256", "a" * 64),
])
def test_selected_checkpoint_replay_refuses_changed_binding(selected, tmp_path, field, value):
    _, pack, _ = selected
    changed = deepcopy(pack)
    changed["agent_session"][field] = value
    with pytest.raises(LLMProxyError):
        selected_checkpoint_replays(tmp_path, "session", changed)


def test_selected_checkpoint_replay_refuses_tampered_bytes(selected, tmp_path):
    path, pack, _ = selected
    path.write_bytes(path.read_bytes() + b" ")
    with pytest.raises(LLMProxyError):
        selected_checkpoint_replays(tmp_path, "session", pack)


def test_selected_checkpoint_must_authenticate_even_after_digest_matches(selected, tmp_path):
    path, pack, _ = selected
    envelope = json.loads(path.read_bytes())
    envelope["ciphertext"] = "fixture-corruption"
    raw = json.dumps(envelope).encode()
    path.write_bytes(raw)
    pack["agent_session"]["continuation_input_sha256"] = hashlib.sha256(raw).hexdigest()
    with pytest.raises(LLMProxyError):
        selected_checkpoint_replays(tmp_path, "session", pack)


def _managed_selected(selected, root):
    from pal.bunshin.paths import role_session_attempt_directory
    original, pack, assistant = selected
    path = role_session_attempt_directory(root, "session", "attempt/fixture") / "continuation-input.json"
    path.parent.mkdir(parents=True)
    path.write_bytes(original.read_bytes())
    pack = deepcopy(pack)
    pack["agent_session"]["continuation_input_path"] = str(path)
    return path, pack, assistant


def test_native_selected_checkpoint_replay_uses_exact_managed_file_without_portable_open(selected, tmp_path, native_module, monkeypatch):
    from pathlib import Path
    from tests.legacy_host.role import llm_replay_authority as module
    path, pack, assistant = _managed_selected(selected, tmp_path)
    expected = selected_checkpoint_replays(tmp_path, "session", pack)
    assert expected == (assistant,)
    source = module.NativeCheckpointReplayObserver(native_module)

    def forbidden(*args, **kwargs):
        pytest.fail("selected replay observer entered portable file or authentication owner")

    monkeypatch.setattr(module, "open_agent_session_checkpoint", forbidden)
    monkeypatch.setattr(Path, "read_bytes", forbidden)
    assert source(tmp_path, "session", pack, attempt_id="attempt/fixture") == expected
    assert source(tmp_path, "new", {}, attempt_id="new-attempt") == ()
    assert source(tmp_path, "new", {"agent_session": {"session_id": "new"}}, attempt_id="new-attempt") == ()
    binding = pack["agent_session"]
    raw = native_module.RoleCheckpointReplay(1).observe((str(tmp_path), "session", path.parent.name,
        binding["continuation_input_sha256"], "workflow", "stage", 1))
    assert raw[:5] == (0, 0, 5, 0, 0)
    assert isinstance(json.loads(raw[5]), list)
    assert "coroutine_state" not in raw[5]
    refused = native_module.RoleCheckpointReplay(1).observe((str(tmp_path), "session", path.parent.name,
        "0" * 64, "workflow", "stage", 1))
    assert refused[0] == 4 and refused[5] == ""
    old = native_module.RoleCheckpointReplay(0).observe((str(tmp_path), "session", path.parent.name,
        binding["continuation_input_sha256"], "workflow", "stage", 1))
    assert old[0] == 1 and old[5] == ""


@pytest.mark.parametrize("change", ["digest", "workflow", "stage", "fence", "path", "attempt", "changed", "symlink", "authentication"])
def test_native_selected_checkpoint_replay_refusals_are_explicit(selected, tmp_path, native_module, change):
    from tests.legacy_host.role.llm_replay_authority import NativeCheckpointReplayObserver
    path, pack, _ = _managed_selected(selected, tmp_path)
    binding = pack["agent_session"]
    attempt = "attempt/fixture"
    if change == "digest":
        binding["continuation_input_sha256"] = "0" * 64
    elif change == "workflow":
        binding["workflow_id"] = "other"
    elif change == "stage":
        binding["stage_key"] = "other"
    elif change == "fence":
        binding["fencing_token"] = True
    elif change == "path":
        binding["continuation_input_path"] = str(selected[0])
    elif change == "attempt":
        attempt = "different-attempt"
    elif change == "changed":
        path.write_bytes(path.read_bytes() + b" ")
    elif change == "symlink":
        path.unlink()
        path.symlink_to(selected[0])
    elif change == "authentication":
        envelope = json.loads(path.read_bytes())
        envelope["ciphertext"] = "fixture-corruption"
        raw = json.dumps(envelope).encode()
        path.write_bytes(raw)
        binding["continuation_input_sha256"] = hashlib.sha256(raw).hexdigest()
    with pytest.raises(LLMProxyError, match="could not be proved") as refused:
        NativeCheckpointReplayObserver(native_module)(tmp_path, "session", pack, attempt_id=attempt)
    assert refused.value.kind == "local_state" and not refused.value.provider_started


def test_selected_manager_binds_native_checkpoint_replay_source(selected, tmp_path, native_module, monkeypatch):
    import asyncio
    from tests.legacy_host.role import llm_replay_authority as module
    from pal.bunshin.manager import BunshinCatalogService
    from tests.legacy_broker_manager import LegacyBrokerManager
    from pal.foundation import PalV2Database
    from pal.llm.secret_store import EncryptedFileSecretStore, SecretRef
    from tests.test_bunshin_llm_transport import ALL_MODELS
    _, pack, assistant = _managed_selected(selected, tmp_path)
    db = PalV2Database(tmp_path / "pal.sqlite3")
    db.initialize(ALL_MODELS)
    EncryptedFileSecretStore(tmp_path / "secrets.json").set_secret(SecretRef("fixture"), "synthetic-key")
    monkeypatch.setattr("pal.core.native_backend.load_native_extension", lambda: native_module)
    manager = None
    try:
        manager = LegacyBrokerManager(tmp_path, native_model_service=True)
        assert isinstance(manager.checkpoint_replays, module.NativeCheckpointReplayObserver)
        monkeypatch.setattr(module, "open_agent_session_checkpoint", lambda *args, **kwargs: pytest.fail("portable checkpoint decrypt"))
        messages = manager.checkpoint_replays(tmp_path, "session", pack, attempt_id="attempt/fixture")
        assert messages == (assistant,)
        broker = manager.native_semantic_broker
        assert broker is not None
        broker.seed_scope("bunshin:fixture", messages)
        assert broker.health()["llm_semantic_replay_proof_count"] == 1
        asyncio.run(manager.close_all())
        monkeypatch.setattr(native_module, "ROLE_CHECKPOINT_REPLAY_ENABLED", 0)
        monkeypatch.setattr(BunshinCatalogService, "bootstrap", lambda *args: pytest.fail("bootstrap entered before replay ABI admission"))
        with pytest.raises(RuntimeError, match="native Manager checkpoint replay contract unavailable"):
            LegacyBrokerManager(tmp_path, native_model_service=True)
    finally:
        if manager is not None and manager.native_semantic_broker is not None:
            asyncio.run(manager.close_all())
        db.close()


def test_native_checkpoint_replay_preserves_wide_values_and_refuses_invalid_history(selected, tmp_path, native_module):
    from pal.bunshin.checkpoint import open_agent_session_checkpoint
    from tests.legacy_host.role.llm_replay_authority import NativeCheckpointReplayObserver
    path, pack, _ = _managed_selected(selected, tmp_path)
    private = open_agent_session_checkpoint(tmp_path, json.loads(path.read_bytes()), read_only=True)
    turns = private["runtime_snapshot"]["modules"]["memory"]["payload"]["l1_turns"]
    turns[0]["messages"][1]["replay"]["payload"]["opaque_number"] = 2**100
    source = NativeCheckpointReplayObserver(native_module)

    def publish():
        raw = json.dumps(seal_agent_session_checkpoint(tmp_path, private)).encode()
        path.write_bytes(raw)
        pack["agent_session"]["continuation_input_sha256"] = hashlib.sha256(raw).hexdigest()

    publish()
    expected = selected_checkpoint_replays(tmp_path, "session", pack)
    assert source(tmp_path, "session", pack, attempt_id="attempt/fixture") == expected
    assert expected[0].replay.payload["opaque_number"] == 2**100
    turns[0]["messages"][0]["role"] = "invalid-role"
    publish()
    with pytest.raises(LLMProxyError):
        selected_checkpoint_replays(tmp_path, "session", pack)
    with pytest.raises(LLMProxyError):
        source(tmp_path, "session", pack, attempt_id="attempt/fixture")


def test_direct_native_checkpoint_replay_observation(selected, tmp_path, direct_driver):
    import os
    import subprocess
    path, pack, _ = _managed_selected(selected, tmp_path)
    binding = pack["agent_session"]
    command = [str(direct_driver), "replay", str(tmp_path), "session", path.parent.name,
               binding["continuation_input_sha256"], "workflow", "stage", "1"]
    if os.environ.get("PAL_NATIVE_CHECKPOINT_REPLAY_MEMCHECK") == "1":
        command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                   "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *command]
    completed = subprocess.run(command, check=True, capture_output=True, text=True)
    result = json.loads(completed.stdout)
    assert result["code"] == result["file_code"] == result["auth_code"] == result["system"] == 0
    assert isinstance(json.loads(result["turns"]), list)
    if os.environ.get("PAL_NATIVE_CHECKPOINT_REPLAY_MEMCHECK") == "1":
        assert "ERROR SUMMARY: 0 errors" in completed.stderr
