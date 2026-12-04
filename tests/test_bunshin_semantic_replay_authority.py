"""Replay can be seeded only from the exact selected encrypted role safe point."""
from copy import deepcopy
import hashlib
import json

import pytest

from pal.bunshin.checkpoint import seal_agent_session_checkpoint
from pal.bunshin.llm_proxy import LLMProxyError
from pal.bunshin.llm_replay_authority import selected_checkpoint_replays
from pal.llm.ir import LLMMessageIR, MessageRole, ReplayEnvelope, TextPartIR, WireShape
from pal.llm.serde import message_to_payload
from pal.memory.persistence.contracts import RuntimeSnapshotIdentity, RUNTIME_SNAPSHOT_SCHEMA_VERSION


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
