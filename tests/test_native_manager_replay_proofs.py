"""Exact canonical proof parity, including opaque extension numeric values."""
from __future__ import annotations

from dataclasses import replace
import hashlib
import json
from random import Random

import pytest

from tests.legacy_host.role.manager_replay_ledger import ReplayLedger
from tests.legacy_host.role.manager_replay_proofs import ReplayProofCodec, compact_replay_value
from pal.llm.compaction import NATIVE_WINDOW_KEY
from pal.llm.ir import LLMMessageIR, MessageRole, PromptRegionIR, ReplayEnvelope, TextPartIR, WireShape
from pal.llm.serde import message_to_payload
from tests.test_native_live_bridge import native_module  # noqa: F401


def legacy_digest(value, compact=False):
    material = json.dumps(value, ensure_ascii=False, sort_keys=True,
        allow_nan=False, separators=(",", ":")).encode()
    return ("compact:" if compact else "") + hashlib.sha256(material).hexdigest()


def test_native_proof_codec_matches_old_message_digest_and_ignores_owner_satellites(native_module):
    selected = ReplayProofCodec.native(native_module)
    portable = ReplayProofCodec.portable()
    replay = ReplayEnvelope(WireShape.OPENAI_RESPONSE, "e", "m", {
        "wide": 2**100, "negative": -(2**100), "text": "中文\x00\t😀\n\\\"",
        "values": [True, False, None, 1, 1.0, -0.0, 5e-324, 1e+100, {"é": "a", "e\u0301": "b"}],
    }, source_payload={"opaque": [7, {"z": 6}]})
    message = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("ordinary proof"),), message_id="reply",
                           replay=replay, metadata={"owner_fixture": {"irrelevant": 2**120}})
    payload = message_to_payload(message)
    old = legacy_digest({key: payload[key] for key in ("message_id", "role", "state", "parts", "replay")})
    assert selected.message(message) == portable.message(message) == old
    changed = replace(message, metadata={"private": "not hashed"}, prompt_region=PromptRegionIR.SETTLED_HISTORY)
    assert selected.message(changed) == old
    assert selected.message(replace(changed, parts=(TextPartIR("different"),))) != old
    assert selected.message(replace(changed, message_id="other")) != old
    assert selected.message(replace(changed, replay=None)) is None


def test_native_proof_codec_compact_uses_exact_verified_window_value(native_module):
    selected = ReplayProofCodec.native(native_module)
    replay = ReplayEnvelope(WireShape.OPENAI_RESPONSE, "e", "m", {
        NATIVE_WINDOW_KEY: {"version": 1, "origin": "fixture"},
        "output": [{"type": "compaction", "encrypted_content": "synthetic"}],
    })
    message = LLMMessageIR(MessageRole.ASSISTANT, (), message_id="old-id",
        semantic_kind="conversation_continuity", replay=replay)
    expected = legacy_digest(compact_replay_value(replay), compact=True)
    assert selected.compact(replay) == selected.message(message) == expected
    assert selected.message(replace(message, message_id="new-id")) == expected
    assert selected.ordinary(message) != selected.ordinary(replace(message, message_id="new-id"))
    with pytest.raises(ValueError, match="invalid native compaction window"):
        selected.compact(replace(replay, payload={NATIVE_WINDOW_KEY: {"version": 1, "origin": "fixture"}}))


def test_native_canonical_proof_matches_independent_json_for_nested_values(native_module):
    rng = Random(43)
    atoms = [None, False, True, 0, 1, -1, 2**100, -(2**90), -0.0, 1.0,
             5e-324, -1e+100, 1e-20, "中文", "\x00\x1f\t\f\r\b\n\\\"", "é", "e\u0301", "😀"]
    keys = ["a", "z", "é", "e\u0301", "😀", "中", "\x00", "\""]

    def tree(depth):
        if not depth or rng.randrange(3) == 0:
            return rng.choice(atoms)
        if rng.randrange(2):
            return [tree(depth-1) for _ in range(rng.randrange(4))]
        return {key: tree(depth-1) for key in rng.sample(keys, rng.randrange(5))}

    compile_proof = native_module.compile_role_replay_proof
    for _ in range(200):
        payload = {"message_id": "id", "role": "assistant", "state": "complete",
            "parts": [{"kind": "fixture", "value": tree(4)}], "replay": {"opaque": tree(4)}}
        assert compile_proof((False, payload)) == (0, legacy_digest(payload))
        compact = {"endpoint_id": "e", "model_id": "m", "wire_shape": "openai_response",
            "payload": {"opaque": tree(4)}, "source_payload": None}
        assert compile_proof((True, compact)) == (0, legacy_digest(compact, compact=True))


def test_native_canonical_proof_rejects_invalid_values_without_digest(native_module, monkeypatch):
    compile_proof = native_module.compile_role_replay_proof
    base = {"message_id": "id", "role": "assistant", "state": "complete", "parts": [], "replay": {}}
    for value in (float("nan"), float("inf"), {1: "non-string key"}, object()):
        payload = {**base, "replay": {"invalid": value}}
        status, digest = compile_proof((False, payload))
        assert status != 0 and not digest
    cycle = []
    cycle.append(cycle)
    status, digest = compile_proof((False, {**base, "replay": {"cycle": cycle}}))
    assert status != 0 and not digest
    assert compile_proof((False, {**base, "unowned": "field"}))[0] != 0
    monkeypatch.setattr(native_module, "ROLE_REPLAY_PROOF_ENABLED", 0)
    with pytest.raises(RuntimeError, match="native Manager replay proof codec unavailable"):
        ReplayLedger.native(native_module)
