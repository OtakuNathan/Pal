"""Existing authenticated role record codec only; no role process or tool effects."""
from __future__ import annotations

import asyncio
import json
import os
from pathlib import Path
import subprocess
import sys
from types import SimpleNamespace

import pytest

from pal.bunshin.checkpoint import AgentSessionCheckpointError, open_agent_session_checkpoint, seal_agent_session_checkpoint
from pal.bunshin.native_checkpoint import NativeRoleCheckpointOpener
from pal.foundation.encryption import ensure_runtime_snapshot_key
from tests.test_bunshin_checkpoint import _private_checkpoint
from tests.test_native_live_bridge import native_module  # noqa: F401


def test_native_seal_uses_existing_key_and_legacy_v8_record(native_module, tmp_path):
    key = ensure_runtime_snapshot_key(tmp_path)
    before = key.read_bytes(), key.stat().st_ino, key.stat().st_mtime_ns
    private = _private_checkpoint()
    private["coroutine_state"]["opaque"] = {"wide": 10**1000, "text": "私有角色🌈"}
    private["runtime_snapshot"]["modules"]["opaque"] = {"value": 10**1000}
    owner = NativeRoleCheckpointOpener(native_module)
    observed = owner.seal(tmp_path, private)
    legacy = seal_agent_session_checkpoint(tmp_path, private)
    assert {k: v for k, v in observed.items() if k != "ciphertext"} == {k: v for k, v in legacy.items() if k != "ciphertext"}
    assert observed["ciphertext"] != legacy["ciphertext"]
    assert open_agent_session_checkpoint(tmp_path, observed, read_only=True) == private
    assert owner.open(tmp_path, observed, read_only=True) == private
    assert owner.open(tmp_path, legacy, read_only=True) == private
    assert (key.read_bytes(), key.stat().st_ino, key.stat().st_mtime_ns) == before


def test_native_seal_missing_key_never_provisions_runtime(native_module, tmp_path):
    root = tmp_path / "missing"
    with pytest.raises(AgentSessionCheckpointError, match="cannot be sealed"):
        NativeRoleCheckpointOpener(native_module).seal(root, _private_checkpoint())
    assert not root.exists()


@pytest.mark.parametrize("defect,code", [
    ("invalid-identity", 5), ("missing-coroutine", 6), ("missing-snapshot", 7),
    ("invalid-snapshot", 8), ("snapshot-mismatch", 9), ("negative-counter", 10),
    ("coerced-counter", 10), ("duplicate", 5),
])
def test_native_seal_refuses_malformed_private_data_without_releasing_plaintext(native_module, tmp_path, defect, code):
    key = ensure_runtime_snapshot_key(tmp_path)
    previous = key.read_bytes()
    private = _private_checkpoint()
    if defect == "invalid-identity":
        private["sequence"] = True
    elif defect == "missing-coroutine":
        private.pop("coroutine_state")
    elif defect == "missing-snapshot":
        private.pop("runtime_snapshot")
    elif defect == "invalid-snapshot":
        private["runtime_snapshot"]["schema_version"] = "999"
    elif defect == "snapshot-mismatch":
        private["runtime_snapshot"]["workflow_id"] = "private mismatched identity"
    elif defect == "negative-counter":
        private["coroutine_state"]["llm_round_count"] = -1
    elif defect == "coerced-counter":
        private["coroutine_state"]["tool_call_count"] = "3"
    raw = json.dumps(private, ensure_ascii=False)
    if defect == "duplicate":
        raw = raw.replace('"sequence": 1', '"sequence": 1, "sequence": 1', 1)
    native = native_module.RoleCheckpointAuthentication(6)
    received, system, envelope, field = native.seal(str(tmp_path), raw)
    assert received == code and system == 0 and envelope == ""
    assert "private mismatched identity" not in field
    assert key.read_bytes() == previous
    assert native_module.RoleCheckpointAuthentication(5).seal(str(tmp_path), raw) == (1, 0, "", "")


@pytest.mark.parametrize("case", ["valid", "missing-key", "invalid-counter", "mismatched-snapshot"])
def test_native_seal_direct_no_exceptions_receipt(native_module, tmp_path, case):
    configured = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not configured:
        pytest.skip("native direct build not supplied")
    binary = Path(configured) / "native_role_checkpoint_auth_driver"
    root = tmp_path / "root"
    if case != "missing-key":
        ensure_runtime_snapshot_key(root)
    private = _private_checkpoint()
    if case == "invalid-counter":
        private["coroutine_state"]["llm_round_count"] = True
    if case == "mismatched-snapshot":
        private["runtime_snapshot"]["stage_key"] = "private wrong stage"
    raw = json.dumps(private, ensure_ascii=False)
    args = [str(binary), "seal", str(root)]
    if os.environ.get("PAL_NATIVE_ROLE_SEAL_MEMCHECK") == "1":
        args = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                "--errors-for-leak-kinds=definite,indirect,possible", *args]
    result = subprocess.run(args, input=raw + "\n", capture_output=True, text=True, timeout=30)
    assert result.returncode == 0, result.stderr
    direct = json.loads(result.stdout)
    code, system, envelope, field = native_module.RoleCheckpointAuthentication(6).seal(str(root), raw)
    assert (direct["code"], direct["system"], direct["field"]) == (code, system, field)
    if case == "valid":
        assert code == 0
        assert open_agent_session_checkpoint(root, json.loads(direct["envelope"]), read_only=True) == private
        assert open_agent_session_checkpoint(root, json.loads(envelope), read_only=True) == private
    else:
        assert direct["envelope"] == envelope == "" and code != 0


def test_selected_worker_checkpoint_data_facade_uses_bound_native_codec(native_module, tmp_path, monkeypatch):
    from pal.bunshin import checkpoint as legacy
    from pal.bunshin.runner_components.models import BunshinRuntimeBundle
    from pal.bunshin.runner_components.session_checkpoints import SessionCheckpoints
    from pal.memory import MemoryService

    ensure_runtime_snapshot_key(tmp_path)
    output = tmp_path / "private" / "continuation-output.json"
    metadata = {"agent_session": {"session_id": "session-1", "workflow_id": "workflow-1",
                                  "stage_key": "module:module-a:implementation", "fencing_token": 1,
                                  "continuation_output_path": str(output), "continuation_input_path": str(output)}}
    private = _private_checkpoint()

    class Snapshot:
        async def snapshot(self, identity):
            return {**private["runtime_snapshot"], **identity.to_dict()}

    codec = NativeRoleCheckpointOpener(native_module)
    bundle = BunshinRuntimeBundle(None, None, MemoryService(l2_store=None), None, Snapshot(), checkpoint_codec=codec)
    component = SessionCheckpoints(None, None, None, None, None, None, SimpleNamespace(metadata=metadata), tmp_path)
    monkeypatch.setattr(component, "agent_session_static_identity", lambda _bundle: {
        "workflow_id": private["workflow_id"], "stage_key": private["stage_key"], "runtime_spec_hash": private["runtime_spec_hash"],
    })
    monkeypatch.setattr(component, "capture_coroutine_state", lambda *a, **kw: dict(private["coroutine_state"]))
    monkeypatch.setattr(component, "continuation_is_restart_safe", lambda *a, **kw: True)

    def forbidden(*args, **kwargs):
        pytest.fail("selected role checkpoint entered the portable codec")

    with monkeypatch.context() as patch:
        patch.setattr(legacy, "seal_agent_session_checkpoint", forbidden)
        patch.setattr(legacy, "open_agent_session_checkpoint", forbidden)
        patch.setattr(legacy, "normalize_agent_session_checkpoint", forbidden)
        asyncio.run(component.persist_agent_session_checkpoint(
            bundle, SimpleNamespace(memory_service=bundle.memory_service), SimpleNamespace(),
            initial_instruction="private fixture", response_keys=[],
        ))
        assert output.is_file()
        restored = component.load_agent_session_checkpoint({}, session_id="session-1", bundle=bundle)
        assert restored == private
    assert open_agent_session_checkpoint(tmp_path, json.loads(output.read_text()), read_only=True) == private


def test_selected_role_cold_composition_refuses_pre_sealing_image(native_module, tmp_path, monkeypatch):
    from pal.bunshin.ipc import BUNSHIN_NATIVE_MODEL_RPC_ENV
    from pal.bunshin.runner_components import runtime_build

    class PreviousCodecImage:
        ROLE_CHECKPOINT_AUTH_ENABLED = 5

        def __getattr__(self, name):
            return getattr(native_module, name)

    monkeypatch.setenv(BUNSHIN_NATIVE_MODEL_RPC_ENV, "1")
    monkeypatch.setattr("pal.core.native_backend.load_native_extension", lambda: PreviousCodecImage())
    monkeypatch.setattr(runtime_build, "PalV2Database", lambda *args, **kwargs: pytest.fail("codec failure entered runtime construction"))
    with pytest.raises(RuntimeError, match="native role checkpoint authentication unavailable"):
        runtime_build.build_slim_bunshin_runtime(tmp_path, llm_authority="manager_proxy", run_id="private-role-fixture")
    assert not list(tmp_path.iterdir())



def test_native_sealed_record_opens_in_independent_pinned_legacy_process(native_module, tmp_path):
    configured = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not configured:
        pytest.skip("independent legacy checkout not supplied")
    checkout = Path(configured).resolve()
    assert subprocess.check_output(["git", "-C", str(checkout), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    assert not subprocess.check_output(["git", "-C", str(checkout), "status", "--porcelain", "--", "src"], text=True).strip()
    ensure_runtime_snapshot_key(tmp_path)
    private = _private_checkpoint()
    private["coroutine_state"]["opaque"] = 10**1000
    envelope = NativeRoleCheckpointOpener(native_module).seal(tmp_path, private)
    code = """
import json,sys
from pathlib import Path
from pal.bunshin.checkpoint import open_agent_session_checkpoint
print(json.dumps(open_agent_session_checkpoint(Path(sys.argv[1]),json.load(sys.stdin),read_only=True)))
"""
    result = subprocess.run([sys.executable, "-c", code, str(tmp_path)], cwd=checkout, text=True,
                            input=json.dumps(envelope), capture_output=True, check=True,
                            env={**os.environ, "PYTHONPATH": str(checkout / "src")})
    assert json.loads(result.stdout) == private
