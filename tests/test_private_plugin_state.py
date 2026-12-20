"""A read-only cutover retains a rollback point and never remounts stale rows."""
import sqlite3
from pathlib import Path

import pytest

from pal.plugins.private_state import SCHEMAS, SELECTION, rollback_copy, split


def _seed(root: Path):
    with sqlite3.connect(root / "pal.sqlite3") as db:
        db.executescript("""
          CREATE TABLE pal_runtime_settings(setting_key TEXT PRIMARY KEY,setting_value TEXT NOT NULL,updated_at TEXT NOT NULL);
          INSERT INTO pal_runtime_settings VALUES('active_web_search_provider_id','fixture','today'),
                                                  ('unrelated','marker','today');
          CREATE TABLE llm_endpoints(endpoint TEXT);
          INSERT INTO llm_endpoints VALUES('private');
          CREATE TABLE behavior_skills(skill_id TEXT PRIMARY KEY,module_id TEXT,title TEXT,summary TEXT,manual_text TEXT,
            source_kind TEXT,activation_terms_blob TEXT,capability_refs_blob TEXT,metadata_blob TEXT, enabled INTEGER,
            created_at TEXT,updated_at TEXT);
          INSERT INTO behavior_skills VALUES('first','example','before','','hello','learned','[]','[]','{}',1,'today','today');
        """)


def test_partition_and_rollback(tmp_path):
    _seed(tmp_path)
    baseline = (tmp_path / "pal.sqlite3").read_bytes()
    data = split(tmp_path)
    assert data["stores"]["skill"]["behavior_skills"]["count"] == 1
    for name, models in SCHEMAS.items():
        p = tmp_path / "sidecars" / name / "pal.sqlite3"
        assert p.stat().st_mode & 0o077 == 0
        with sqlite3.connect(p) as db:
            tables = {r[0] for r in db.execute("SELECT name FROM sqlite_schema WHERE type='table'")}
            if name == "web_search":
                assert db.execute("SELECT setting_key FROM pal_runtime_settings").fetchall() == [(SELECTION,)]
                tables.remove("pal_runtime_settings")
            assert tables == {model._meta.table_name for model in models}
            if name == "skill":
                assert db.execute("UPDATE behavior_skills SET title='after'").rowcount == 1
    with pytest.raises(FileExistsError):
        split(tmp_path)
    dest = tmp_path / "old.sqlite3"
    rollback_copy(tmp_path, dest)
    assert (tmp_path / "pal.sqlite3").read_bytes() == baseline
    with sqlite3.connect(dest) as db:
        assert db.execute("SELECT title FROM behavior_skills").fetchone() == ("after",)
        assert db.execute("SELECT endpoint FROM llm_endpoints").fetchone() == ("private",)
        assert db.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key='unrelated'").fetchone() == ("marker",)
    with pytest.raises(FileExistsError):
        rollback_copy(tmp_path, dest)
    with sqlite3.connect(tmp_path / "pal.sqlite3") as db:
        db.execute("UPDATE behavior_skills SET title='legacy edit'")
    with pytest.raises(ValueError, match="Conflicting"):
        rollback_copy(tmp_path, tmp_path / "conflict")
    assert not (tmp_path / "conflict").exists()


def test_no_publication_on_schema_mismatch(tmp_path):
    _seed(tmp_path)
    with sqlite3.connect(tmp_path / "pal.sqlite3") as db:
        db.execute("CREATE TABLE proactive_runs(unsupported TEXT)")
    with pytest.raises(ValueError, match="proactive_runs"):
        split(tmp_path)
    assert not list(tmp_path.glob("*sidecars*"))



def _legacy(root):
    import json
    from pal.bunshin.checkpoint import seal_agent_session_checkpoint
    from pal.bunshin.schema import ensure_bunshin_schema
    from pal.foundation.background_inbox import BackgroundInbox
    from tests.test_bunshin_checkpoint import _private_checkpoint

    root.mkdir()
    _seed(root)
    plan = root / "config/native_tool_providers.json"
    plan.parent.mkdir()
    plan.write_text(json.dumps({"modules": ["pal.plugins_builtin.bunshin.native_tools", "pal.execution.native_tools",
                                            "pal.plugins_builtin.skill.native_tools", "pal.plugins.native_tools"]}))
    for value in ("SKILL/manual/skill.json", "artifacts/managed/readme.md", "data/bunshin/runtime/role-roots/run_abc/marker"):
        p = root / value
        p.parent.mkdir(parents=True)
        p.write_text(value)
    with sqlite3.connect(root / "pal.sqlite3") as db:
        db.execute("CREATE TABLE channel_endpoints(endpoint_id TEXT,channel_kind TEXT,binding_key TEXT)")
        db.execute("INSERT INTO channel_endpoints VALUES('socket_default','socket',?)", (str(root / "pal.sock"),))
    from peewee import SqliteDatabase
    from pal.artifact.models import ArtifactRecordModel, ArtifactRepresentationModel
    private = SqliteDatabase(root / "pal.sqlite3")
    with private.bind_ctx(SCHEMAS["artifact"]), private:
        private.create_tables(SCHEMAS["artifact"])
        original = str(root / "artifacts/managed/readme.md")
        ArtifactRecordModel.create(artifact_id="file", kind="document", turn_id="t", scope_key="pal:resident",
                                   original_path=original, normalized_path=original)
        ArtifactRepresentationModel.create(representation_id="body", artifact_id="file", representation_kind="text",
                                           path=original)
    payload = _private_checkpoint()
    envelope = seal_agent_session_checkpoint(root, payload)
    db_path = root / "data/bunshin/bunshin.sqlite3"
    with sqlite3.connect(db_path) as db:
        ensure_bunshin_schema(db)
        db.execute("INSERT INTO bunshin_role_sessions(session_id,workflow_id,aggregate_type,aggregate_id,role,created_at,updated_at) "
                   "VALUES ('session-1','workflow-1','fixture','fixture','fixture','now','now')")
        db.execute("INSERT INTO bunshin_role_checkpoint_heads VALUES(?,?)", ("session-1", json.dumps(envelope)))
    current = db_path.parent / "checkpoints/session-1/current.json"
    current.parent.mkdir(parents=True)
    current.write_text(json.dumps(envelope))
    BackgroundInbox(root).publish("w1", {"workflow_id": "w1"}, delivery_status="pending")
    return plan.read_bytes(), payload


def test_snapshot_round_trip_and_role_identity(tmp_path):
    import json
    from pal.bunshin.checkpoint import open_agent_session_checkpoint
    from pal.foundation.background_inbox import BackgroundInbox
    from pal.plugins.migration import migrate_copy

    base, candidate, rollback = (tmp_path / sub for sub in ("old", "new", "restored"))
    plan, payload = _legacy(base)
    summary = migrate_copy(base, candidate)
    assert summary["role_checkpoints"] == 2 and summary["artifact_paths"] == 3
    assert summary["role_model_access"]["status"] == "not_granted"
    assert "--host-plan" in summary["role_model_access"]["advice"]
    owner = candidate / "sidecars/bunshin"
    key_path = "data/security/runtime_state.key"
    assert (owner / key_path).read_bytes() != (base / key_path).read_bytes()
    assert (owner / "roles/run_abc/marker").is_file()
    assert not (candidate / "data/bunshin").exists()
    assert not (candidate / "data/background-inbox.sqlite3").exists()
    assert not (candidate / "SKILL").exists()
    assert not (base / "sidecars").exists()
    assert BackgroundInbox(candidate).pending() == BackgroundInbox(base).pending()
    BackgroundInbox(candidate).update_delivery("w1", "delivered")
    (candidate / "sidecars/skill/SKILL/manual/skill.json").write_text("new")
    assert migrate_copy(candidate, rollback, reverse=True)["role_checkpoints"] == 2
    assert (rollback / "SKILL/manual/skill.json").read_text() == "new"
    assert (rollback / "artifacts/managed/readme.md").is_file()
    assert (rollback / "data/bunshin/runtime/role-roots/run_abc/marker").is_file()
    assert (rollback / "config/native_tool_providers.json").read_bytes() == plan
    assert not (rollback / "sidecars").exists()
    assert BackgroundInbox(rollback).pending()[0]["delivery_status"] == "delivered"
    for tree in (owner, rollback):
        with sqlite3.connect(tree / "data/bunshin/bunshin.sqlite3") as db:
            envelope, = db.execute("SELECT envelope_json FROM bunshin_role_checkpoint_heads").fetchone()
        current = (tree / "data/bunshin/checkpoints/session-1/current.json").read_text()
        for raw in (current, envelope):
            assert "secret task" not in raw
            assert open_agent_session_checkpoint(tree, json.loads(raw), read_only=True) == payload
    for tree in (base, candidate / "sidecars/artifact", rollback):
        with sqlite3.connect(tree / "pal.sqlite3") as db:
            old = str(tree / "artifacts/managed/readme.md")
            assert db.execute("SELECT original_path,normalized_path FROM artifact_records").fetchone() == (old, old)
            assert db.execute("SELECT path FROM artifact_representations").fetchone() == (old,)
            assert Path(old).read_text() == "artifacts/managed/readme.md"
    for tree in (base, candidate, rollback):
        with sqlite3.connect(tree / "pal.sqlite3") as db:
            assert db.execute("SELECT binding_key FROM channel_endpoints").fetchone() == (str(tree / "pal.sock"),)


def test_cutover_rejects_unreviewed_names_and_damaged_checkpoint(tmp_path):
    from pal.bunshin.checkpoint import AgentSessionCheckpointError
    from pal.plugins.migration import convert_providers, migrate_copy
    with pytest.raises(ValueError, match="No unique"):
        convert_providers({"modules": ["custom.tools"]})
    with pytest.raises(ValueError, match="Conflicting"):
        convert_providers({"modules": ["pal.execution.native_tools", "pal_shell_native.native_tools"]})
    root = tmp_path / "old"
    _legacy(root)
    current = root / "data/bunshin/checkpoints/session-1/current.json"
    current.write_text("{}")
    with pytest.raises(AgentSessionCheckpointError):
        migrate_copy(root, tmp_path / "new")
    assert not (tmp_path / "new").exists()
    assert current.read_text() == "{}"


def test_offline_mobile_display_and_channel_state_round_trip(tmp_path):
    import json
    from pal.plugins.layout import installed_root
    from pal.plugins.migration import migrate_copy

    base, candidate, previous = (tmp_path / name for name in ("old", "new", "restored"))
    _legacy(base)
    old = base / "config/native_tool_providers.json"
    plan = json.loads(old.read_text())
    plan["modules"].extend(("pal.plugins_builtin.emotion.native_tools", "pal.plugins_builtin.android_pairing.native_tools",
                            "pal.community.android_browser.native_tools", "pal.community.desktop_avatar_emotion.native_tools"))
    plan["observation_plugins"] = {"oled_status": "oled_status_runtime", "st7789_face": "st7789_face_runtime"}
    plan["role_models"] = {"endpoints": ["test-1"], "environment": ["FIXTURE_KEY"]}
    old.write_text(json.dumps(plan))
    provider = base / "channel/providers/voice_intercom/provider.toml"
    provider.parent.mkdir(parents=True)
    provider.write_text('provider_id="voice_intercom"\n[native_physical]\nendpoint_types=["phone_voice"]\n')
    with sqlite3.connect(base / "pal.sqlite3") as db:
        db.executescript("""
          DROP TABLE llm_endpoints;
          CREATE TABLE llm_endpoints(endpoint_id TEXT,enabled INTEGER,transport TEXT,auth_kind TEXT,credential_ref TEXT);
          INSERT INTO llm_endpoints VALUES ('test-1',1,'http','api_key_ref','FIXTURE_KEY');
        """)
        db.execute("INSERT INTO channel_endpoints VALUES('mobile','phone_voice','local')")
        db.execute("INSERT INTO channel_endpoints VALUES('tg','telegram','local')")
    entries = {"channel.desktop_avatar": "data/desktop_avatar/skins/pal/manifest.json",
               "channel.voice_intercom": "data/channel/mobile/token", "channel.telegram": "data/channel/tg/offset",
               "channel.android_companion": "data/android_companion/devices.json", "android_browser": "data/android_browser/config.toml",
               "oled_status": "data/oled_status/remote.json", "st7789_face": "data/face_sidecar/config"}
    for key, path in entries.items():
        (base / path).parent.mkdir(parents=True, exist_ok=True)
        (base / path).write_text(key)
    item = base / "data/result-snapshots/reference"
    item.parent.mkdir()
    item.write_text("immutable")
    item.chmod(0o400)
    migrate_copy(base, candidate)
    assert (candidate / item.relative_to(base)).stat().st_mode & 0o777 == 0o400
    new = json.loads((candidate / old.relative_to(base)).read_text())
    assert new["role_models"] == plan["role_models"]
    assert new["providers"]["android_browser"]["on_request"]["android.browser.v1"] == "channel.android_companion"
    assert new["providers"]["st7789_face"]["entry"] == "portal_host.py"
    for key, path in entries.items():
        assert installed_root(candidate, key).stat().st_mode & 0o077 == 0
        owned = installed_root(candidate, key) / path
        assert not (candidate / path).exists() and owned.read_text() == key
        assert owned.stat().st_mode & 0o077 == 0
        owned.write_text("new-" + key)
    with sqlite3.connect(candidate / "pal.sqlite3") as db:
        db.execute("DELETE FROM channel_endpoints WHERE endpoint_id='mobile'")
    migrate_copy(candidate, previous, reverse=True)
    for key, path in entries.items():
        assert (previous / path).read_text() == "new-" + key
        assert (base / path).read_text() == key
    assert (previous / "config/native_tool_providers.json").read_bytes() == old.read_bytes()


@pytest.mark.parametrize("address", ["../SKILL", "/abs", ".", "..", "a/b"])
def test_migration_never_uses_endpoint_as_path(tmp_path, address):
    from pal.plugins.migration import migrate_copy
    source = tmp_path / "old"
    _legacy(source)
    with sqlite3.connect(source / "pal.sqlite3") as db:
        db.execute("INSERT INTO channel_endpoints VALUES(?,'voice_intercom','none')", (address,))
    with pytest.raises(ValueError, match="channel state"):
        migrate_copy(source, tmp_path / "new")
    assert not (tmp_path / "new").exists()


def test_observer_and_role_grants_require_exact_identification():
    from pal.plugins.migration import convert_providers
    for bad in ({"observation_plugins": {"extra": "unreviewed"}},
                {"observation_plugins": {"oled_status": "misbound"}},
                {"modules": ["pal.plugins_builtin.bunshin.native_tools"], "role_models": {"endpoints": ["x", "x"]}},
                {"role_models": {"endpoints": ["unowned"]}}):
        with pytest.raises(ValueError):
            convert_providers(bad)


def test_offline_role_model_grant_requires_exact_endpoints_and_no_live_secret(tmp_path, monkeypatch):
    from pal.plugins.layout import roster
    from pal.plugins.migration import migrate_copy

    source = tmp_path / "old"
    _legacy(source)
    with sqlite3.connect(source / "pal.sqlite3") as db:
        db.executescript("""
            DROP TABLE llm_endpoints;
            CREATE TABLE llm_endpoints(endpoint_id TEXT, enabled INTEGER, transport TEXT, auth_kind TEXT, credential_ref TEXT);
            INSERT INTO llm_endpoints VALUES ('allowed',1,'http','api_key_ref','FIXTURE_TOKEN'),
              ('disabled',0,'http','api_key_ref','ANOTHER_TOKEN');
        """)
    monkeypatch.delenv("FIXTURE_TOKEN", raising=False)
    plan = roster({"bunshin": {}, "skill": {}}, management=True, execution=True)
    candidate = tmp_path / "new"
    for endpoints, variables in ((["allowed"], ["ANOTHER_TOKEN"]), (["disabled"], []), (["missing"], []), ([], [])):
        with pytest.raises(ValueError, match="[Rr]ole"):
            migrate_copy(source, candidate, host_plan={**plan, "role_models": {"endpoints": endpoints, "environment": variables}})
        assert not candidate.exists()
    plan["role_models"] = {"endpoints": ["allowed"], "environment": ["FIXTURE_TOKEN"]}
    report = migrate_copy(source, candidate, host_plan=plan)
    assert report["role_model_access"] == {"status": "configured", "count": 1}
    assert "FIXTURE_TOKEN" not in str(report)


def _shell_evidence(root, value):
    from pal.foundation.encryption import EncryptedJsonEnvelopeCodec

    path = root / "data/remote/files.v1"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(EncryptedJsonEnvelopeCodec(root, "pal.remote.files.v1").encrypt(value))
    return path


def _settled():
    return {"scopes": {"one": {"target": 1, "revision": 2, "scope": "main", "epoch": "epoch",
                               "binding": "endpoint", "worker_id": "desktop", "lifetime": "session",
                               "live": {}, "pending": [], "unresolved": {}, "closed": True}},
            "calls": {"receipt": {"key": "one"}}}


def _local_config(base):
    from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

    (base / "remote").mkdir()
    secret = Ed25519PrivateKey.generate()
    (base / "remote/pal-main-remote.key").write_text(secret.private_bytes_raw().hex())
    local = base / "config/local-worker.toml"
    local.write_text('client_id = "pal-main"\nworker_id = "local-worker"\n'
                     f'client_public_key = "{secret.public_key().public_bytes_raw().hex()}"\n'
                     f"socket_path = '{base}/data/local-worker/worker.sock' # local only\n")
    return local


def test_shell_identity_checkpoint_and_session_sequence_round_trip():
    import json
    import tempfile
    import tomllib
    from pal.foundation.encryption import EncryptedJsonEnvelopeCodec
    from pal.plugins.migration import migrate_copy

    # macOS runner TMPDIRs can exhaust sun_path after adding the owner path.
    with tempfile.TemporaryDirectory(dir="/tmp") as private:
        base, candidate, rollback = (Path(private).resolve() / name for name in ("old", "new", "back"))
        _legacy(base)
        local = _local_config(base)
        identity = "remote/pal-main-remote.key"
        client = base / identity
        route = base / "config/remote.toml"
        route.write_text('[[targets]]\ntarget = 1\nssh_host = "fixture"\n'
                         f'client_key = "{client}"\nssh_identity = "/external/fake"\n'
                         f'socket_path = "{base}/data/local-worker/worker.sock"\n'
                         'known_hosts = "/external/fixture"\n')
        ledger = Path("data/local-shell/next-id")
        (base / ledger).parent.mkdir()
        (base / ledger).write_text(json.dumps({"next": 1 << 47}))
        evidence = _settled()
        record = _shell_evidence(base, evidence)
        original = (record.read_bytes(), local.read_bytes(), route.read_bytes())
        key = Path("data/security/runtime_state.key")
        master = (base / key).read_bytes()
        for step, (src, dest, restored) in enumerate(((base, candidate, False), (candidate, rollback, True))):
            receipt = migrate_copy(src, dest, reverse=restored)
            assert receipt["shell_checkpoints"] == 1
            owner = dest if restored else dest / "sidecars/remote"
            if not restored:
                assert not any((dest / p).exists() for p in (ledger, identity, "data/remote/files.v1"))
            assert (owner / identity).read_bytes() == client.read_bytes()
            assert (owner / identity).stat().st_mode & 0o077 == 0
            local_copy = (owner / "config/local-worker.toml").read_text()
            assert "# local only" in local_copy
            assert tomllib.loads(local_copy)["socket_path"] == str(owner / "data/local-worker/worker.sock")
            assert (owner / "data/local-worker").is_dir()
            target = tomllib.loads((owner / "config/remote.toml").read_text())["targets"][0]
            assert target["client_key"] == str(owner / identity)
            assert target["socket_path"] == str(base / "data/local-worker/worker.sock")
            assert target["ssh_identity"] == "/external/fake"
            assert json.loads((owner / ledger).read_text())["next"] == (1 << 47) + step * (1 << 20)
            assert ((owner / key).read_bytes() == master) == restored
            transfer = owner / "data/remote/files.v1"
            assert transfer.stat().st_mode & 0o077 == 0
            assert transfer.read_bytes() != original[0]
            assert EncryptedJsonEnvelopeCodec(owner, "pal.remote.files.v1", read_only=True).decrypt(
                transfer.read_text()) == evidence
            if not restored:
                evidence["scopes"]["one"]["revision"] += 1
                _shell_evidence(owner, evidence)
                (owner / ledger).write_text(json.dumps({"next": (1 << 47) + (1 << 20)}))
        assert (record.read_bytes(), local.read_bytes(), route.read_bytes()) == original


def test_shell_migration_rejects_overlong_worker_socket_before_publication(tmp_path):
    from pal.plugins.migration import migrate_copy

    base, dest = tmp_path / "old", tmp_path / ("x" * 108)
    _legacy(base)
    local = _local_config(base)
    before = local.read_bytes()
    with pytest.raises(ValueError, match="socket-safe destination"):
        migrate_copy(base, dest)
    assert local.read_bytes() == before
    assert not dest.exists() and not list(tmp_path.glob(".private-*"))


@pytest.mark.parametrize("problem", ["live", "pending", "unresolved", "tampered", "missing_owner",
                                     "key_link", "wrong_client", "external_socket", "quoted_key"])
def test_shell_migration_refuses_unresolved_or_rebound_state(tmp_path, problem):
    from pal.plugins.migration import migrate_copy

    base, new = tmp_path / "old", tmp_path / "new"
    _legacy(base)
    value = _settled()
    if problem in ("live", "unresolved", "pending"):
        value["scopes"]["one"][problem] = ["write-1"] if problem == "pending" else {"write-1": {}}
    if problem == "missing_owner":
        value["calls"]["receipt"]["key"] = "absent"
    record = _shell_evidence(base, value)
    if problem == "tampered":
        record.write_text("bad")
    if problem == "key_link":
        current = base / "data/security/runtime_state.key"
        current.rename(current.with_suffix(".original"))
        current.symlink_to(current.with_suffix(".original").name)
    if problem in ("wrong_client", "external_socket"):
        local = _local_config(base)
        if problem == "wrong_client":
            (base / "remote/pal-main-remote.key").write_text("aa" * 32)
        else:
            local.write_text(local.read_text().replace(str(base), "/external"))
    if problem == "quoted_key":
        (base / "remote").mkdir()
        key = base / "remote/client"
        key.write_text("fixture")
        (base / "config/remote.toml").write_text(f'[[targets]]\n"client_key" = "{key}"\n')
    before = record.read_text()
    with pytest.raises(ValueError):
        migrate_copy(base, new)
    assert record.read_text() == before
    assert not new.exists() and not list(tmp_path.glob(".private-*"))


@pytest.mark.skipif(not hasattr(sqlite3.Connection, "enable_load_extension"),
                    reason="requires loadable SQLite extensions")
def test_sqlite_vec_store_retains_vector_search_across_owner_migration(tmp_path):
    from contextlib import closing
    import sqlite_vec
    from pal.plugins.migration import migrate_copy

    def connect(root):
        db = sqlite3.connect(root / "memory/generations/initial/memory.sqlite3")
        db.enable_load_extension(True)
        try:
            sqlite_vec.load(db)
        finally:
            db.enable_load_extension(False)
        return db

    old, new, back = (tmp_path / name for name in ("old", "new", "back"))
    _legacy(old)
    (old / "memory/generations/initial").mkdir(parents=True)
    with closing(connect(old)) as db, db:
        db.execute("CREATE VIRTUAL TABLE embeddings USING vec0(e float[3])")
        db.execute("""INSERT INTO embeddings(rowid,e) VALUES (1,'[1,0,0]'),(2,'[0,1,0]')""")
    migrate_copy(old, new)
    migrate_copy(new, back, reverse=True)
    for root in (new, back):
        with closing(connect(root)) as db:
            assert db.execute("SELECT rowid FROM embeddings WHERE e MATCH '[0,1,0]' AND k=2 "
                              "ORDER BY distance").fetchall() == [(2,), (1,)]
