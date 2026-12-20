"""Passive role checkpoint route evidence. No workers, tool calls or live provider."""
from __future__ import annotations

from contextlib import closing
import fcntl
import hashlib
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys

import pytest

from pal.bunshin.checkpoint import seal_agent_session_checkpoint
from pal.bunshin.schema import ensure_bunshin_schema
from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR, ReplayEnvelope, WireShape
from pal.llm.serde import message_to_payload
from tests.isolated_demo.developer.test_native_endpoint_insert import declaration, invoke
from tests.isolated_demo.developer.test_native_endpoint_mutation import setup, dump_state
from tests.isolated_demo.developer.test_native_endpoint_replacement_check import check


def seed(root):
    setup(root)
    source = declaration()
    source["capabilities_blob"]["replay_endpoint_aliases"] = {"fixture-alias": "0" * 64}
    result = invoke(root, data=json.dumps(source))
    assert result.returncode == 0, result.stderr
    role = root / "data/bunshin"
    role.mkdir(parents=True)
    path = role / "bunshin.sqlite3"
    with closing(sqlite3.connect(path)) as db, db:
        ensure_bunshin_schema(db)
    return source, role, path


def checkpoint(root, *, preferred="fixture-new", opaque="fixture-alias", version="6", modify=None):
    identity = {
        "logical_coroutine_id": "session-1", "workflow_id": "workflow-1", "stage_key": "fixture",
        "sequence": 1, "producer_fencing_token": 1, "runtime_spec_hash": "fixture-spec",
    }
    message = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("private fixture text"),), message_id="message",
                           replay=ReplayEnvelope(WireShape.OPENAI_COMPLETION, opaque, "new",
                                                 {"reasoning_content": "private fixture reasoning"}))
    payload = {**identity, "coroutine_state": {"preferred_llm_endpoint_id": preferred, "initial_instruction": "private role metadata"},
               "runtime_snapshot": {"schema_version": "1", **identity,
                                    "modules": {"memory": {"schema_version": version, "payload": {"l1_turns": [
                                        {"turn_id": "turn", "state": "settled", "revision": 0, "metadata": {},
                                         "messages": [message_to_payload(message)]}
                                    ]}}}}}
    if modify is not None:
        modify(payload)
    return seal_agent_session_checkpoint(root, payload)


def add_session(db):
    db.execute("INSERT INTO bunshin_role_sessions(session_id,workflow_id,aggregate_type,aggregate_id,role,created_at,updated_at) VALUES (?,?,?,?,?,?,?)",
               ("session-1", "workflow-1", "fixture", "fixture", "fixture", "", ""))


def add_assignment(db, identity, state, spec, ref):
    db.execute("""INSERT INTO bunshin_role_assignments
        (assignment_id,assignment_key,request_hash,session_id,workflow_id,aggregate_type,aggregate_id,role,mode,
         role_profile_id,family_binding_sha,input_fingerprint,execution_spec_json,submission_kind,state,created_at,updated_at)
        VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)""",
        (identity, identity, "fixture", "session-1", "workflow-1", "fixture", "fixture", "fixture", "fixture",
         "fixture", "fixture", "fixture", json.dumps(spec), "fixture", state, "", ""))
    db.execute("""INSERT INTO bunshin_role_attempts
        (attempt_id,assignment_id,attempt_index,lease_resource_key,fencing_token,prompt_pack_ref_json,started_at,updated_at)
        VALUES (?,?,?,?,?,?,?,?)""", (identity + "-attempt", identity, 1, "", 1, json.dumps(ref), "", ""))


def artifact(role, value):
    data = json.dumps(value).encode()
    spec = {"artifact_type": "fixture", "schema_version": "1", "media_type": "application/json"}
    digest = hashlib.sha256(b"fixture\0" + b"1\0" + b"application/json\0" + data).hexdigest()
    path = role / "artifacts/sha256" / digest[:2] / digest
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    return {"sha256": digest, **spec, "byte_size": len(data), "durable": True}, path


def legacy_conflicts(root, endpoints):
    configured = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not configured:
        pytest.skip("independent pinned legacy tree required")
    legacy = Path(configured).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    result = subprocess.run([sys.executable, "-c", """
import json, sys
from pathlib import Path
from pal.wizard.endpoint_migration import _check_history
from pal.llm.schema import LLMEndpointSchemaError
blocked = []
for endpoint in json.loads(sys.argv[2]):
    try:
        _check_history(Path(sys.argv[1]), {endpoint})
    except LLMEndpointSchemaError:
        blocked.append(endpoint)
print(json.dumps(blocked))
""", str(root), json.dumps(endpoints)], cwd=legacy, env=dict(os.environ, PYTHONPATH=str(legacy / "src")),
                            capture_output=True, text=True, timeout=30)
    assert result.returncode == 0, result.stderr
    return sorted(json.loads(result.stdout))


def changed(source):
    return {**source, "base_url": source["base_url"] + "/changed"}


def test_role_history_uses_authenticated_checkpoint_and_typed_artifact(tmp_path):
    source, role, path = seed(tmp_path)
    envelope = checkpoint(tmp_path)
    ref, body = artifact(role, {"nested": {"preferred_endpoint_id": "fixture-alias"}})
    with closing(sqlite3.connect(path)) as db, db:
        add_session(db)
        db.execute("INSERT INTO bunshin_role_checkpoint_heads VALUES (?,?)", ("session-1", json.dumps(envelope)))
        add_assignment(db, "active", "queued", {"nested": {"endpoint_id": "fixture-new"}}, ref)
        # Settled attempts do not keep a route dependency or require old
        # invocation artifact contents to be opened.
        add_assignment(db, "settled", "settled", {"endpoint_id": "fixture-unused"}, {"sha256": "bad"})
    before = dump_state(tmp_path)
    role_bytes = path.read_bytes()
    key = tmp_path / "data/security/runtime_state.key"
    key_bytes = key.read_bytes()
    result = check(tmp_path, changed(source))
    assert result.returncode == 2, result
    report = json.loads(result.stdout)
    assert report["role_history_checked"] and not report["role_history_unverified"]
    assert report["role_quiescence"] == "stopped"
    assert sorted(report["role_conflicts"]) == legacy_conflicts(tmp_path, ["fixture-new", "fixture-alias"])
    assert set(report["role_conflicts"]) == {"fixture-new", "fixture-alias"}
    assert "private fixture" not in result.stdout + result.stderr and "private role" not in result.stdout + result.stderr
    assert path.read_bytes() == role_bytes and key.read_bytes() == key_bytes and dump_state(tmp_path) == before
    # Stopped does not imply that retained history is compatible.
    refusal = check(tmp_path, changed(source), operation="replace")
    assert refusal.returncode == 2 and set(json.loads(refusal.stdout)["role_conflicts"]) == {"fixture-new", "fixture-alias"}
    assert path.read_bytes() == role_bytes and dump_state(tmp_path) == before

    # Restoring an unbound predecessor must not bypass retained role checks.
    legacy = dict(source["capabilities_blob"])
    del legacy["native_model"]
    with closing(sqlite3.connect(tmp_path / "pal.sqlite3")) as db, db:
        db.execute("UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id=?",
                   (json.dumps(legacy), source["endpoint_id"]))
    before = dump_state(tmp_path)
    for operation in ("check-replacement", "replace"):
        result = check(tmp_path, source, operation=operation, first_binding=True)
        assert result.returncode == 2, result
        report = json.loads(result.stdout)
        assert set(report["role_conflicts"]) == {"fixture-new", "fixture-alias"}
        assert report["extent"] == 0 and dump_state(tmp_path) == before
        assert path.read_bytes() == role_bytes and key.read_bytes() == key_bytes


def test_replacement_observes_the_private_manager_key_and_lifecycle(tmp_path):
    from pal.plugins.migration import migrate_copy

    root = tmp_path / "legacy"
    root.mkdir()
    source, _, path = seed(root)
    (root / "config").mkdir(exist_ok=True)
    (root / "config/native_tool_providers.json").write_text('{"modules":["pal.plugins_builtin.bunshin.native_tools"]}')
    with closing(sqlite3.connect(path)) as db, db:
        add_session(db)
        db.execute("INSERT INTO bunshin_role_checkpoint_heads VALUES (?,?)", ("session-1", json.dumps(checkpoint(root))))
    new = tmp_path / "private"
    migrate_copy(root, new)
    actual = check(new, changed(source))
    assert actual.returncode == 2, actual
    report = json.loads(actual.stdout)
    assert report["role_history_checked"] and not report["role_history_unverified"], report
    assert set(report["role_conflicts"]) == {"fixture-new", "fixture-alias"}
    manager = new / "sidecars/bunshin/data/bunshin/manager.sock"
    manager.touch()
    denied = check(new, changed(source))
    assert denied.returncode == 2 and json.loads(denied.stdout)["role_history_unverified"]


def test_empty_role_store_does_not_provision_crypto_key(tmp_path):
    source, role, path = seed(tmp_path)
    key = tmp_path / "data/security/runtime_state.key"
    assert not key.exists()
    before = path.read_bytes()
    result = check(tmp_path, changed(source))
    assert result.returncode == 0, result
    report = json.loads(result.stdout)
    assert report["role_history_checked"] and report["role_conflicts"] == [] and not report["role_history_unverified"]
    assert report["role_quiescence"] == "stopped"
    assert not key.exists() and path.read_bytes() == before
    lock = role.parent / ".bunshin-lifecycle.lock"
    with lock.open("a+b") as stream:
        fcntl.flock(stream.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
        result = check(tmp_path, changed(source))
        assert result.returncode == 2 and not json.loads(result.stdout)["role_history_checked"]
    assert not key.exists()
    result = check(tmp_path, changed(source), operation="replace")
    assert result.returncode == 0, result
    assert not key.exists() and path.read_bytes() == before


def test_compatible_stopped_role_history_allows_replacement(tmp_path):
    source, role, path = seed(tmp_path)
    envelope = checkpoint(tmp_path, preferred="fixture-other", opaque="fixture-other")
    ref, _ = artifact(role, {"endpoint_id": "fixture-other"})
    with closing(sqlite3.connect(path)) as db, db:
        add_session(db)
        db.execute("INSERT INTO bunshin_role_checkpoint_heads VALUES (?,?)", ("session-1", json.dumps(envelope)))
        add_assignment(db, "active", "queued", {"endpoint_id": "fixture-other"}, ref)
    before = dump_state(tmp_path)
    role_bytes = path.read_bytes()
    key = tmp_path / "data/security/runtime_state.key"
    key_bytes = key.read_bytes()
    target = changed(source)
    result = check(tmp_path, target)
    assert result.returncode == 0, result
    assert json.loads(result.stdout)["role_quiescence"] == "stopped"
    result = check(tmp_path, target, operation="replace")
    assert result.returncode == 0, result
    assert path.read_bytes() == role_bytes and key.read_bytes() == key_bytes
    assert dump_state(tmp_path)[1:] == before[1:]
    with closing(sqlite3.connect(tmp_path / "pal.sqlite3")) as db:
        assert db.execute("SELECT base_url FROM llm_endpoints WHERE endpoint_id=?", (source["endpoint_id"],)).fetchone() == (target["base_url"],)


@pytest.mark.parametrize("name", ["manager.sock", "manager.port", "../.bunshin-archive-cutover.json"])
def test_role_publication_refuses_offline_replacement(tmp_path, name):
    source, role, path = seed(tmp_path)
    publication = role / name
    publication.write_bytes(b"fixture publication")
    before = dump_state(tmp_path)
    for operation in ("check-replacement", "replace"):
        result = check(tmp_path, changed(source), operation=operation)
        assert result.returncode == 2, result
        report = json.loads(result.stdout)
        assert report["role_quiescence"] == "unverified" and report["role_history_unverified"]
    assert dump_state(tmp_path) == before and publication.read_bytes() == b"fixture publication"


def test_live_local_group_evidence_refuses_offline_replacement(tmp_path):
    source, role, path = seed(tmp_path)
    # This fixture records the test's own group, not a role worker or external target.
    with closing(sqlite3.connect(path)) as db, db:
        db.execute("INSERT INTO bunshin_leases(resource_key,fencing_token,metadata_json) VALUES (?,?,?)",
                   ("fixture-lease", 1, json.dumps({"process_group_id": os.getpgrp()})))
    before = dump_state(tmp_path)
    role_bytes = path.read_bytes()
    for operation in ("check-replacement", "replace"):
        result = check(tmp_path, changed(source), operation=operation)
        assert result.returncode == 2, result
        report = json.loads(result.stdout)
        assert report["role_history_checked"] and report["role_history_unverified"]
        assert report["role_quiescence"] == "unverified"
    assert dump_state(tmp_path) == before and path.read_bytes() == role_bytes


@pytest.mark.skipif(not sys.platform.startswith("linux"), reason="Linux birth identity observation")
def test_local_birth_evidence_and_stopped_fixture(tmp_path):
    from pal.bunshin.workspace_resources import process_group_birth

    source, role, path = seed(tmp_path)
    # Only a sleeping test-owned process, with a private process group.
    with subprocess.Popen([sys.executable, "-c", "import time; time.sleep(60)"], start_new_session=True) as child:
        try:
            birth = process_group_birth(child.pid)
            assert birth
            with closing(sqlite3.connect(path)) as db, db:
                db.execute("INSERT INTO bunshin_leases(resource_key,fencing_token,metadata_json) VALUES (?,?,?)",
                           ("fixture-lease", 1, json.dumps({"process_group_id": child.pid, "process_group_birth": birth})))
            before = dump_state(tmp_path)
            role_bytes = path.read_bytes()
            result = check(tmp_path, changed(source), operation="replace")
            assert result.returncode == 2, result
            report = json.loads(result.stdout)
            assert report["role_history_checked"] and report["role_quiescence"] == "live"
            assert dump_state(tmp_path) == before and path.read_bytes() == role_bytes
        finally:
            child.terminate()
            child.wait(timeout=10)
    result = check(tmp_path, changed(source), operation="replace")
    assert result.returncode == 0, result
    assert path.read_bytes() == role_bytes and dump_state(tmp_path)[1:] == before[1:]


@pytest.mark.parametrize("kind", ["authentication", "identity", "history_schema", "artifact_digest", "artifact_link", "assignment_json", "duplicate_json", "role_schema"])
def test_role_history_refuses_unreadable_or_unverified_evidence(tmp_path, kind):
    source, role, path = seed(tmp_path)
    envelope = checkpoint(tmp_path, version="999" if kind == "history_schema" else "6")
    if kind == "authentication":
        token = envelope["ciphertext"]
        envelope["ciphertext"] = ("A" if token[12] != "A" else "B").join((token[:12], token[13:]))
    elif kind == "identity":
        envelope["sequence"] = 2
    ref, body = artifact(role, {"endpoint_id": "fixture-new"})
    if kind == "artifact_digest":
        body.write_text('{"endpoint_id":"different"}')
    elif kind == "artifact_link":
        original = body.with_name("other")
        body.rename(original)
        body.symlink_to(original)
    with closing(sqlite3.connect(path)) as db, db:
        add_session(db)
        db.execute("INSERT INTO bunshin_role_checkpoint_heads VALUES (?,?)", ("session-1", json.dumps(envelope)))
        add_assignment(db, "active", "queued", {"endpoint_id": "fixture-new"}, ref)
        if kind == "assignment_json":
            db.execute("UPDATE bunshin_role_assignments SET execution_spec_json='invalid-json'")
        elif kind == "duplicate_json":
            db.execute("UPDATE bunshin_role_assignments SET execution_spec_json=?", ('{"endpoint_id":"one","endpoint_id":"two"}',))
        elif kind == "role_schema":
            db.execute("UPDATE bunshin_schema_meta SET schema_value='999' WHERE schema_key='schema_version'")
    before = dump_state(tmp_path)
    role_bytes = path.read_bytes()
    result = check(tmp_path, changed(source))
    assert result.returncode == 2, result
    report = json.loads(result.stdout)
    assert report["role_history_unverified"] and not report["role_history_checked"] and report["role_history_code"] != 0
    assert report["role_conflicts"] == [] and dump_state(tmp_path) == before and path.read_bytes() == role_bytes


@pytest.mark.parametrize("kind", ["wide-opaque", "numeric-schema", "wrong-row", "snapshot-mismatch", "invalid-snapshot",
                                  "wide-metrics", "noncanonical-sequence"])
def test_stopped_role_history_uses_same_authenticated_record_contract(tmp_path, kind):
    source, role, path = seed(tmp_path)

    def modify(payload):
        if kind == "wide-opaque":
            # These are not route-bearing fields. They must not enter a
            # bounded DOM number domain before relevant history selection.
            wide = 10**1000
            payload["coroutine_state"]["opaque"] = wide
            payload["runtime_snapshot"]["modules"]["opaque-module"] = {"opaque": wide}
            payload["runtime_snapshot"]["modules"]["memory"]["payload"]["opaque"] = wide
        elif kind == "numeric-schema":
            payload["runtime_snapshot"]["schema_version"] = 1
        elif kind == "snapshot-mismatch":
            payload["runtime_snapshot"]["workflow_id"] = "private mismatched workflow"
        elif kind == "invalid-snapshot":
            payload["runtime_snapshot"]["schema_version"] = "999"

    envelope = checkpoint(tmp_path, modify=modify)
    if kind == "wide-metrics":
        envelope["metrics"]["opaque"] = 10**1000
    if kind == "noncanonical-sequence":
        # Equality after DOM number coercion is not the typed v8 contract.
        envelope["sequence"] = 1.0
    with closing(sqlite3.connect(path)) as db, db:
        add_session(db)
        if kind == "wrong-row":
            db.execute("UPDATE bunshin_role_sessions SET session_id='different-session'")
        db.execute("INSERT INTO bunshin_role_checkpoint_heads VALUES (?,?)",
                   ("different-session" if kind == "wrong-row" else "session-1", json.dumps(envelope)))
    before = dump_state(tmp_path)
    role_bytes = path.read_bytes()
    key = tmp_path / "data/security/runtime_state.key"
    key_bytes = key.read_bytes()
    result = check(tmp_path, changed(source))
    report = json.loads(result.stdout)
    assert result.returncode == 2, report
    if kind in {"wide-opaque", "numeric-schema", "wide-metrics"}:
        assert report["role_history_checked"] and not report["role_history_unverified"]
        assert sorted(report["role_conflicts"]) == legacy_conflicts(tmp_path, ["fixture-new", "fixture-alias"])
        assert set(report["role_conflicts"]) == {"fixture-new", "fixture-alias"}
    else:
        assert report["role_history_unverified"] and not report["role_history_checked"]
        assert report["role_history_code"] == 4 and report["role_conflicts"] == []
    assert "private mismatched workflow" not in result.stdout + result.stderr
    assert dump_state(tmp_path) == before and path.read_bytes() == role_bytes and key.read_bytes() == key_bytes
