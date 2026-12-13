from tests.core_factory import build_core
import argparse
import asyncio
from contextlib import closing
import json
from types import SimpleNamespace
from unittest.mock import Mock

import pytest

from tests.legacy_host.runtime import PalCore
from pal.execution import register_with_core
from pal.main import _build_parser
from pal.memory.maintenance import MemoryBackendOwner
from pal.memory.capabilities import register_with_core as register_memory
from pal.memory.storage import MemoryStorage
from pal.memory import embedding_migration as migration
from pal.shared import IntrospectionResult
from tests.test_native_live_bridge import native_module  # noqa: F401


class Embeddings:
    provider_id = "fixture"
    transport = "fixture"
    text_processing_version = "search_text_v1"

    def __init__(self, config):
        self.model_name = config.embedding_ollama_model_name
        self.model_revision = config.embedding_model_revision or None

    @property
    def configuration_fingerprint(self):
        return f"fixture:{self.model_name}:{self.model_revision}"

    def embed_documents(self, texts):
        return [[1.0, 0.0] if self.model_name == "old" else [0.0, 1.0] for text in texts]

    def embed_query(self, text):
        return self.embed_documents([text])[0]


@pytest.fixture
def stored_memory(tmp_path, monkeypatch):
    (tmp_path / "pal.sqlite3").touch()
    (tmp_path / "config.toml").write_text('[core]\nuntouched = "keep"\n[memory]\nembedding_ollama_model_name = "old"\nkeep_recent_tool_messages = 9\n')
    storage = MemoryStorage(tmp_path)
    storage.create_initial()
    repo = storage.open()
    repo.Fact.create(fact_id="one", summary="alpha", search_text="alpha")
    repo.Fact.create(fact_id="two", summary="beta", search_text="beta")
    repo.close()
    monkeypatch.setattr(migration, "build_ollama_embedding_provider_from_config", Embeddings)
    patch = tmp_path / "patch.json"
    patch.write_text(json.dumps({"model_name": "new", "model_revision": "v2"}))
    return tmp_path, storage, patch


def command(name, patch=None, batch=1):
    return argparse.Namespace(embedding_command=name, patch_file=patch, batch_size=batch)


def test_migration_reembeds_same_dimension_preserves_references_and_old_pins(stored_memory):
    root, storage, patch = stored_memory
    old = storage.current()
    assert storage.pin("workflow") == old
    plan = migration.run_embedding_command(root, command("plan", patch))
    assert plan["state"]["reembedding_required"] is True
    result = migration.run_embedding_command(root, command("migrate", patch))
    assert result["status"] == "ok", result
    assert result["activation"] == "on_start"
    assert storage.current() != old
    assert storage.pinned("workflow") == old
    assert storage.path(old).is_file()
    repo = storage.open()
    try:
        assert repo.get_document("fact:one")["summary"] == "alpha"
        assert repo.inventory()["ready_embeddings"] == 2
        assert {m.model_name for m in repo.Embedding.select()} == {"new"}
        assert {m.model_revision for m in repo.Embedding.select()} == {"v2"}
    finally:
        repo.close()
    text = (root / "config.toml").read_text()
    assert 'untouched = "keep"' in text and "keep_recent_tool_messages = 9" in text
    assert migration.run_embedding_command(root, command("resume"))["status"] == "ok"
    migration.require_completed_migration(root)


def test_interrupted_rebuild_keeps_source_current_and_resumes(stored_memory, monkeypatch):
    root, storage, patch = stored_memory
    old = storage.current()
    config = (root / "config.toml").read_bytes()
    original = Embeddings.embed_documents
    calls = []
    def interrupt(self, texts):
        calls.append(list(texts))
        if len(calls) == 2:
            raise RuntimeError("fixture transport interrupted")
        return original(self, texts)
    monkeypatch.setattr(Embeddings, "embed_documents", interrupt)
    failed = migration.run_embedding_command(root, command("migrate", patch))
    assert failed["status"] == "error"
    assert storage.current() == old
    assert (root / "config.toml").read_bytes() == config
    with pytest.raises(RuntimeError, match="incomplete"):
        migration.require_completed_migration(root)
    completed = migration.run_embedding_command(root, command("resume"))
    assert completed["status"] == "ok", completed
    assert completed["state"]["candidate_generation"] == failed["state"]["candidate_generation"]
    assert len(calls) == 4  # completed first batch is not recomputed; final call verifies retrieval


def test_cli_parser_routes_backend_and_embedding_commands():
    parser = _build_parser()
    parsed = parser.parse_args(["memory", "refresh-indexes", "sqlite_vec_l3", "--limit", "7", "--json"])
    assert parsed.memory_command == "refresh-indexes" and parsed.limit == 7
    assert parser.parse_args(["memory", "embedding", "resume"]).embedding_command == "resume"


def test_resident_controls_reject_unmanaged_swap_and_busy_mutation(tmp_path):
    from pal.memory.service import MemoryService
    from pal.plugins.l3.stubs import MockL3Plugin
    core = build_core()
    register_with_core(core.context)
    memory = MemoryService()
    register_memory(core.context, memory)
    provider = MockL3Plugin(provider_id="fixture")
    memory.register_l3_provider(provider)
    owner = MemoryBackendOwner(core.context, memory)
    try:
        with pytest.raises(ValueError, match="managed generation migration"):
            asyncio.run(owner.dispatch("swap", {"name": "fixture"}))
        assert memory.l3_selector.active_provider_id == "fixture"
        core.memory_maintenance_busy = lambda: True
        with pytest.raises(RuntimeError, match="busy"):
            asyncio.run(owner.dispatch("detach", {"name": "fixture"}))
        assert provider.mounted
    finally:
        core.close()


def test_invalid_batch_does_not_create_pending_migration(stored_memory):
    root, storage, patch = stored_memory
    with pytest.raises(ValueError, match="batch-size"):
        migration.run_embedding_command(root, command("migrate", patch, batch=0))
    assert not migration.journal_path(root).exists()
    migration.require_completed_migration(root)


@pytest.mark.parametrize("after_write", [False, True])
def test_publication_config_interruption_blocks_startup_and_recovers(stored_memory, monkeypatch, after_write):
    root, storage, patch = stored_memory
    old = storage.current()
    original = migration._write_config
    def interrupt(*args):
        if after_write:
            original(*args)
        raise OSError("interrupted configuration publication")
    monkeypatch.setattr(migration, "_write_config", interrupt)
    result = migration.run_embedding_command(root, command("migrate", patch))
    assert result["status"] == "error"
    assert storage.current() != old
    with pytest.raises(RuntimeError, match="incomplete"):
        migration.require_completed_migration(root)
    monkeypatch.setattr(migration, "_write_config", original)
    completed = migration.run_embedding_command(root, command("resume"))
    assert completed["status"] == "ok", completed
    assert storage.current() == result["state"]["candidate_generation"]
    migration.require_completed_migration(root)


def test_live_memory_cli_uses_resident_owner_and_refuses_offline_migration(stored_memory, capsys):
    from pal.control.configuration import CoreConfigurationService
    from pal.memory.cli import run_memory_cli_async
    from pal.memory.service import MemoryService
    from pal.plugins.l3.stubs import MockL3Plugin
    from pal.packages.process import runtime_lease
    root, storage, patch = stored_memory
    async def run():
        core = build_core()
        register_with_core(core.context)
        memory = MemoryService()
        register_memory(core.context, memory)
        memory.register_l3_provider(MockL3Plugin(provider_id="fixture"))
        service = CoreConfigurationService(root, core.context.execution_runtime.lifecycle_gate, core.context.configuration_operations)
        parser = _build_parser()
        def parse(*args):
            return parser.parse_args(["memory", *args, "--runtime-root", str(root), "--json"])
        with runtime_lease(root):
            await service.start_async()
            try:
                assert await run_memory_cli_async(parse("providers")) == 0
                result = json.loads(capsys.readouterr().out)
                assert result["activation"] == "live"
                assert memory.l3_selector.active_provider_id == "fixture"
                assert await run_memory_cli_async(parse("embedding", "migrate", "--patch-file", str(patch))) == 2
                assert "Stop Pal" in json.loads(capsys.readouterr().out)["error"]
                assert not migration.journal_path(root).exists()
                await service.stop_async()
                assert await run_memory_cli_async(parse("providers")) == 2
                assert json.loads(capsys.readouterr().out)["outcome"] == "unknown"
            finally:
                await service.stop_async()
                core.close()
    asyncio.run(run())


def test_resume_refuses_unrelated_config_change_after_publication(stored_memory, monkeypatch):
    root, storage, patch = stored_memory
    original = migration._write_config
    monkeypatch.setattr(migration, "_write_config", lambda *args: (_ for _ in ()).throw(OSError("interrupt")))
    assert migration.run_embedding_command(root, command("migrate", patch))["status"] == "error"
    config = root / "config.toml"
    config.write_text(config.read_text().replace('untouched = "keep"', 'untouched = "changed"'))
    monkeypatch.setattr(migration, "_write_config", original)
    result = migration.run_embedding_command(root, command("resume"))
    assert result["status"] == "error"
    assert "configuration changed" in result["state"]["error"]
    assert 'untouched = "changed"' in config.read_text()


def _resumed_ollama_migration_refuses_a_different_fallback_model(stored_memory, monkeypatch, module=None):
    from pal.memory.embedding import OllamaEmbeddingProvider, build_ollama_embedding_provider_from_config

    root, storage, patch = stored_memory
    with (root / "config.toml").open("a") as stream:
        stream.write('embedding_ollama_remote_base_urls = ["http://remote:11434"]\n')
    if module is not None:
        from pal.memory.native_catalogue import NativeMemoryCatalogueInitialization
        storage = MemoryStorage(root, catalogue_initializer=NativeMemoryCatalogueInitialization(module))
    source = storage.current()
    monkeypatch.setattr(migration, "build_ollama_embedding_provider_from_config",
                        build_ollama_embedding_provider_from_config)
    local_digest = "different-model"
    local_batches = []

    def request(self, method, path, payload):
        remote = self.base_url == "http://remote:11434"
        if path == "/api/tags":
            return {"models": [{"name": self.model_name,
                                "digest": "primary-model" if remote else local_digest}]}
        if remote:
            raise TimeoutError("remote compute unavailable")
        local_batches.append(payload["input"])
        return {"embeddings": [[1.0, 0.0] for _ in payload["input"]]}

    monkeypatch.setattr(OllamaEmbeddingProvider, "_request_json", request)
    failed = migration.run_embedding_command(root, command("migrate", patch), storage=storage)
    assert failed["status"] == "error"
    assert "digest differs" in failed["state"]["error"]
    assert failed["state"]["model_digest"] == "primary-model"
    assert storage.current() == source
    assert not local_batches

    local_digest = "primary-model"
    completed = migration.run_embedding_command(root, command("resume"), storage=storage)
    assert completed["status"] == "ok", completed
    assert completed["state"]["model_digest"] == "primary-model"
    assert completed["state"]["candidate_generation"] == failed["state"]["candidate_generation"]
    assert storage.current() == completed["state"]["candidate_generation"]
    assert len(local_batches) == 3  # Two documents and the verification query.



def test_resumed_ollama_migration_refuses_a_different_fallback_model(stored_memory, monkeypatch):
    _resumed_ollama_migration_refuses_a_different_fallback_model(stored_memory, monkeypatch)


def test_native_resumed_ollama_migration_refuses_a_different_fallback_model(stored_memory, monkeypatch, native_module):
    _resumed_ollama_migration_refuses_a_different_fallback_model(stored_memory, monkeypatch, native_module)


def _setup_upgrade_rebuilds_unidentified_embeddings_and_resumes(
        stored_memory, monkeypatch, legacy_layout, module=None):
    from pal.core.runtime_config import RuntimeConfig
    from pal.memory.embedding_space import read_space
    from pal.memory.service import MemoryService
    from pal.plugins.l3.sqlite_vec import SQLiteVecL3Plugin
    from pal.wizard.cli import run_setup_upgrade

    monkeypatch.setattr("pal.core.native_backend.select_native_module", lambda requested: module)
    root, storage, _ = stored_memory
    config = (root / "config.toml").read_bytes()
    source = storage.open(read_only=True)
    try:
        repo = storage.candidate(source)
    finally:
        source.close()
    try:
        provider = SQLiteVecL3Plugin(service=MemoryService(), repository=repo,
                                    embedding_provider=Embeddings(RuntimeConfig.load(root)))
        provider.prepare_generation(repo)
        assert provider.refresh_indexes()["refreshed"] == 2
        storage.publish_reindexed(repo, source_generation=storage.current(), profile=provider.migration_identity)
        repo.database.execute_sql("DELETE FROM memory_embedding_space")
        if legacy_layout == "monolithic":
            legacy_root = root / "legacy"
            legacy_root.mkdir()
            storage.snapshot(repo, legacy_root / "pal.sqlite3")
            (legacy_root / "config.toml").write_bytes(config)
    finally:
        repo.close()
    if legacy_layout == "monolithic":
        root = legacy_root
        storage = MemoryStorage(root)

    original = Embeddings.embed_documents

    def unavailable(self, texts):
        raise RuntimeError("fixture embedding endpoint unavailable")

    monkeypatch.setattr(Embeddings, "embed_documents", unavailable)
    assert run_setup_upgrade(runtime_root=root) == 2
    failed = migration._read_journal(root)
    assert storage.current() == failed["source_generation"]
    assert (root / "config.toml").read_bytes() == config

    monkeypatch.setattr(Embeddings, "embed_documents", original)
    assert run_setup_upgrade(runtime_root=root) == 0
    assert storage.current() == failed["candidate_generation"]
    assert storage.path(failed["source_generation"]).is_file()
    updated = storage.open(read_only=True)
    try:
        assert updated.inventory()["ready_embeddings"] == 2
        assert updated.get_document("fact:one")["summary"] == "alpha"
        assert read_space(updated.database.connection()).profile["model_name"] == "old"
    finally:
        updated.close()

    monkeypatch.setattr(Embeddings, "embed_documents", unavailable)
    assert run_setup_upgrade(runtime_root=root) == 0
    assert storage.current() == failed["candidate_generation"]
    assert (root / "config.toml").read_bytes() == config



@pytest.mark.parametrize("legacy_layout", ["generation", "monolithic"])
def test_setup_upgrade_rebuilds_unidentified_embeddings_and_resumes(stored_memory, monkeypatch, legacy_layout):
    _setup_upgrade_rebuilds_unidentified_embeddings_and_resumes(stored_memory, monkeypatch, legacy_layout)


@pytest.mark.parametrize("legacy_layout", ["generation", "monolithic"])
def test_native_setup_upgrade_rebuilds_unidentified_embeddings_and_resumes(stored_memory, monkeypatch, legacy_layout, native_module):
    _setup_upgrade_rebuilds_unidentified_embeddings_and_resumes(stored_memory, monkeypatch, legacy_layout, native_module)


def test_native_offline_embedding_command_preserves_owner_and_resumes_committed_receipt(
        stored_memory, native_module, monkeypatch, capsys):
    from pal.memory.cli import run_memory_cli_async
    from pal.memory.native_catalogue import NativeMemoryCatalogueInitialization
    root, portable, patch = stored_memory
    monkeypatch.setattr("pal.core.native_backend.select_native_module", lambda requested: native_module)
    storage = MemoryStorage(root, catalogue_initializer=NativeMemoryCatalogueInitialization(native_module))
    old = storage.current()
    storage.pin("reader")
    monkeypatch.setattr(migration, "_resume", lambda *args, **kwargs: pytest.fail("portable orchestration invoked"))
    with portable.connection(write=True) as db:
        db.execute("CREATE TRIGGER refuse_clear BEFORE DELETE ON memory_settings WHEN OLD.key='frozen_generation' BEGIN SELECT RAISE(ABORT,'fixture'); END")
    args = _build_parser().parse_args(["memory", "embedding", "migrate", "--patch-file", str(patch),
                                       "--batch-size", "1", "--runtime-root", str(root), "--json"])
    assert asyncio.run(run_memory_cli_async(args)) == 2
    capsys.readouterr()
    state = migration._read_journal(root)
    assert state["stage"] == "publishing" and storage.current() == state["candidate_generation"]
    with portable.connection() as db:
        published_at = db.execute("SELECT published_at FROM generations WHERE generation_id=?", (state["candidate_generation"],)).fetchone()[0]
    assert published_at
    assert storage.is_frozen(old) and storage.pinned("reader") == old
    with portable.connection(write=True) as db:
        db.execute("DROP TRIGGER refuse_clear")
    args = _build_parser().parse_args(["memory", "embedding", "resume", "--runtime-root", str(root), "--json"])
    assert asyncio.run(run_memory_cli_async(args)) == 0
    with portable.connection() as db:
        assert db.execute("SELECT published_at FROM generations WHERE generation_id=?", (state["candidate_generation"],)).fetchone()[0] == published_at
    assert not storage.is_frozen(old)
    assert storage.current() == state["candidate_generation"] and storage.pinned("reader") == old
    assert migration._read_journal(root)["stage"] == "completed"
    assert 'embedding_ollama_model_name = "new"' in (root / "config.toml").read_text()


@pytest.mark.parametrize("after_commit", [False, True])
def test_native_configuration_receipt_survives_interrupted_migration(stored_memory, native_module, monkeypatch, capsys, after_commit):
    from pal.memory.cli import run_memory_cli_async
    from pal.memory.native_embedding_configuration import NativeEmbeddingConfiguration
    from pal.memory.native_embedding_journal import NativeEmbeddingJournal, Operation

    root, storage, patch = stored_memory
    old = storage.current()
    monkeypatch.setattr("pal.core.native_backend.select_native_module", lambda requested: native_module)
    monkeypatch.setattr(migration, "_write_config", lambda *args: pytest.fail("legacy config writer invoked"))
    monkeypatch.setattr(migration, "_render_config", lambda *args: pytest.fail("legacy config renderer invoked"))
    monkeypatch.setattr(migration, "_resume", lambda *args, **kwargs: pytest.fail("legacy orchestration invoked"))
    # Actual Native catalogue commit, followed by a refused fence settlement.
    with storage.connection(write=True) as db:
        db.execute("CREATE TRIGGER refuse_clear BEFORE DELETE ON memory_settings WHEN OLD.key='frozen_generation' BEGIN SELECT RAISE(ABORT,'fixture'); END")
    args = _build_parser().parse_args(["memory", "embedding", "migrate", "--patch-file", str(patch),
                                       "--batch-size", "1", "--runtime-root", str(root), "--json"])
    assert asyncio.run(run_memory_cli_async(args)) == 2
    capsys.readouterr()
    state = migration._read_journal(root)
    assert state["stage"] == "publishing"
    assert storage.current() == state["candidate_generation"] != old
    with storage.connection(write=True) as db:
        db.execute("DROP TRIGGER refuse_clear")
    if after_commit:
        # Reconstruct the exact durable boundary after configuration rename
        # and before its final journal acknowledgement, using real owners.
        from pal.memory.native_fence import NativeMemoryFenceRecovery
        NativeMemoryFenceRecovery(native_module).recover(root)
        journal = NativeEmbeddingJournal(native_module).session(root, recover=True)
        state["stage"] = "configuring"
        journal.save(Operation.PUBLISHED, state)
        NativeEmbeddingConfiguration(native_module).settle(
            root, state["patch"], state["config_before_digest"], state["config_target_digest"])
    config = root / "config.toml"
    assert migration._digest(config.read_text()) == state["config_target_digest" if after_commit else "config_before_digest"]
    inode = config.stat().st_ino
    monkeypatch.setattr(migration, "build_ollama_embedding_provider_from_config", lambda *args: pytest.fail("provider reopened after publication"))
    args = _build_parser().parse_args(["memory", "embedding", "resume", "--runtime-root", str(root), "--json"])
    assert asyncio.run(run_memory_cli_async(args)) == 0
    assert storage.current() == state["candidate_generation"]
    completed = migration._read_journal(root)
    assert completed["stage"] == "completed" and completed["config_after_digest"] == state["config_target_digest"]
    assert 'embedding_ollama_model_name = "new"' in config.read_text()
    if after_commit:
        assert config.stat().st_ino == inode


def test_native_configuration_settle_requires_explicit_target_digest(tmp_path, native_module):
    from pal.memory.native_embedding_configuration import NativeEmbeddingConfiguration

    owner = NativeEmbeddingConfiguration(native_module)
    with pytest.raises(ValueError, match="invalid planned"):
        owner.settle(tmp_path, {"model_name": "new"}, migration._digest(""), "")
    assert not (tmp_path / "config.toml").exists()


def test_native_migration_journal_recovers_committed_head_without_portable_io(stored_memory, native_module, monkeypatch, capsys):
    from uuid import UUID
    from pal.memory.cli import run_memory_cli_async

    root, storage, patch = stored_memory
    old = storage.current()
    run_id = UUID("12345678-1234-5678-1234-567812345678")
    monkeypatch.setattr("pal.core.native_backend.select_native_module", lambda requested: native_module)
    archive = root / "memory" / "embedding-migrations"
    mirror = archive / (run_id.hex + ".json")
    mirror.mkdir(parents=True)
    original_read = migration._read_journal
    raw_patch = json.loads(patch.read_text())
    before = migration._config_text(root)
    state = {"run_id": run_id.hex, "stage": "creating", "patch": raw_patch,
             "source_generation": old, "candidate_generation": None,
             "target_identity": migration._identity(migration._target_config(root, raw_patch)),
             "config_before_digest": migration._digest(before),
             "config_target_digest": migration._digest(migration._render_config(before, raw_patch)),
             "refreshed": 0, "remote_only": False}
    # Inject the existing real journal's archive failure before the Native
    # migration owner is entered; the production owner chooses run IDs.
    receipt = native_module.embedding_journal(str(root), 2, "", json.dumps(state))
    assert receipt[0] != 0 and receipt[3] == 1
    monkeypatch.setattr(migration, "_save", lambda *args: pytest.fail("portable journal writer invoked"))
    monkeypatch.setattr(migration, "_read_journal", lambda *args: pytest.fail("portable journal reader invoked"))
    monkeypatch.setattr(migration, "_render_config", lambda *args: pytest.fail("portable config renderer invoked"))

    creating = original_read(root)
    assert creating["candidate_generation"] is None and creating["stage"] == "creating"
    assert creating["run_id"] == run_id.hex and storage.current() == old
    assert (archive / (run_id.hex + ".config-before.toml")).exists()
    mirror.rmdir()

    args = _build_parser().parse_args(["memory", "embedding", "resume", "--runtime-root", str(root), "--json"])
    assert asyncio.run(run_memory_cli_async(args)) == 0
    complete = original_read(root)
    assert complete["stage"] == "completed" and complete["run_id"] == run_id.hex
    assert storage.current() == complete["candidate_generation"] != old
    assert mirror.read_bytes() == migration.journal_path(root).read_bytes()


def test_native_journal_lost_portal_receipt_requires_fresh_session(stored_memory, native_module):
    from uuid import uuid4
    from pal.memory.native_embedding_journal import JournalSession, NativeEmbeddingJournalError, Operation

    root, storage, patch_path = stored_memory
    patch = json.loads(patch_path.read_text())
    before = migration._config_text(root)
    state = {"run_id": uuid4().hex, "stage": "creating", "patch": patch,
             "source_generation": storage.current(), "candidate_generation": None,
             "target_identity": migration._identity(migration._target_config(root, patch)),
             "config_before_digest": migration._digest(before),
             "config_target_digest": migration._digest(migration._render_config(before, patch)),
             "refreshed": 0, "remote_only": False}

    def lost(root, operation, token, record):
        receipt = native_module.embedding_journal(root, operation, token, record)
        if operation == Operation.START:
            assert receipt[:4] == (0, 0, 0, 1)
            raise RuntimeError("fixture lost converted receipt")
        return receipt

    journal = JournalSession(root, lost, recover=True)
    with pytest.raises(NativeEmbeddingJournalError, match="reopen before retrying"):
        journal.save(Operation.START, state)
    assert migration._read_journal(root) == state
    recovered = JournalSession(root, native_module.embedding_journal, recover=True)
    assert recovered.state == state
    recovered.save(Operation.NOTE, {**state, "error": "recovered"})
    assert migration._read_journal(root)["error"] == "recovered"


def test_native_resume_recovers_index_batch_without_recomputing_completed_batch(stored_memory, native_module, monkeypatch, capsys):
    from pal.memory.cli import run_memory_cli_async

    root, storage, patch = stored_memory
    old = storage.current()
    original = Embeddings.embed_documents
    calls = []

    def interrupt(self, texts):
        calls.append(list(texts))
        if len(calls) == 2:
            raise RuntimeError("fixture transport interrupted")
        return original(self, texts)

    monkeypatch.setattr("pal.core.native_backend.select_native_module", lambda requested: native_module)
    for name in ("_start", "_resume", "_config_text", "_target_config", "_identity", "_render_config"):
        monkeypatch.setattr(migration, name, lambda *args, **kwargs: pytest.fail("legacy migration owner invoked"))
    monkeypatch.setattr(migration, "_verify", lambda *args: pytest.fail("legacy verification invoked"))
    monkeypatch.setattr(Embeddings, "embed_documents", interrupt)
    args = _build_parser().parse_args(["memory", "embedding", "migrate", "--patch-file", str(patch),
                                       "--batch-size", "1", "--runtime-root", str(root), "--json"])
    assert asyncio.run(run_memory_cli_async(args)) == 2
    failed = migration._read_journal(root)
    assert failed["stage"] == "reindexing" and failed["refreshed"] == 1
    assert storage.current() == old
    args = _build_parser().parse_args(["memory", "embedding", "resume", "--batch-size", "1", "--runtime-root", str(root), "--json"])
    assert asyncio.run(run_memory_cli_async(args)) == 0
    completed = migration._read_journal(root)
    assert completed["stage"] == "completed" and completed["candidate_generation"] == failed["candidate_generation"]
    assert completed["refreshed"] == 2 and len(calls) == 4
    assert calls[0] != calls[2]


def test_native_numeric_coverage_refuses_zero_vectors(stored_memory, native_module, monkeypatch, capsys):
    from pal.memory.cli import run_memory_cli_async

    root, storage, patch = stored_memory
    old = storage.current()
    monkeypatch.setattr("pal.core.native_backend.select_native_module", lambda requested: native_module)
    monkeypatch.setattr(Embeddings, "embed_documents", lambda self, texts: [[0.0, 0.0] for text in texts])
    args = _build_parser().parse_args(["memory", "embedding", "migrate", "--patch-file", str(patch),
                                       "--batch-size", "1", "--runtime-root", str(root), "--json"])
    assert asyncio.run(run_memory_cli_async(args)) == 2
    failed = migration._read_journal(root)
    assert failed["stage"] == "reindexing" and "coverage" in failed["error"]
    assert storage.current() == old


def test_native_publication_rechecks_vector_proof_after_provider_retrieval(stored_memory, native_module, monkeypatch, capsys):
    from pal.memory.cli import run_memory_cli_async
    from pal.plugins.l3.sqlite_vec import SQLiteVecL3Plugin

    root, storage, patch = stored_memory
    old = storage.current()
    original = SQLiteVecL3Plugin._vector_candidates

    def corrupt_after_retrieval(self, text, *, limit):
        result = original(self, text, limit=limit)
        self.repository.database.execute_sql("UPDATE memory_embedding_vec SET vector_blob=?", (b"[0.0,0.0]",))
        return result

    monkeypatch.setattr("pal.core.native_backend.select_native_module", lambda requested: native_module)
    monkeypatch.setattr(SQLiteVecL3Plugin, "_vector_candidates", corrupt_after_retrieval)
    args = _build_parser().parse_args(["memory", "embedding", "migrate", "--patch-file", str(patch),
                                       "--batch-size", "1", "--runtime-root", str(root), "--json"])
    assert asyncio.run(run_memory_cli_async(args)) == 2
    reply = json.loads(capsys.readouterr().out)
    assert reply["state"]["stage"] == "publishing"
    assert "memory_embedding_vec" in reply["state"]["error"]
    assert reply["native_receipt"]["publication"] == 0
    assert storage.current() == old and not storage.is_frozen(old)


def test_native_embedding_facet_scope_does_not_retain_python_callback(stored_memory, native_module):
    import gc
    import sys
    import weakref
    from pal.memory.native_catalogue import NativeMemoryCatalogueInitialization

    root, portable, patch_file = stored_memory
    storage = MemoryStorage(root, catalogue_initializer=NativeMemoryCatalogueInitialization(native_module))
    with (root / "config.toml").open("a") as stream:
        stream.write('embedding_ollama_keep_alive = "9m"\nembedding_ollama_remote_timeout_seconds = 7.5\n'
                     'embedding_ollama_local_timeout_seconds = 95\nembedding_ollama_fallback_cooldown_seconds = 42\n')
    class Facet:
        def __call__(self, request):
            if request[0] == 5:
                configuration = request[9]
                assert configuration == ("new", "v2", "search_text_v1", "http://127.0.0.1:11434", (), "9m", 7.5, 95.0, 42.0)
                return True, "", json.dumps({"provider_id": "fixture", "model_name": configuration[0],
                    "model_revision": configuration[1] or None,
                    "text_processing_version": configuration[2],
                    "configuration_fingerprint": "fixture:new"}), "", 0
            return (True, "", "", "", 0) if request[0] == 4 else (False, "fixture refusal", "", "", 0)

    for index in range(4):
        facet = Facet()
        before = sys.getrefcount(facet)
        ref = weakref.ref(facet)
        owner = native_module.EmbeddingMigration(str(root))
        result = owner.migrate(str(patch_file), 1, facet) if index == 0 else owner.resume(1, facet)
        assert result[0] == 6 and "fixture refusal" in result[2]
        assert sys.getrefcount(facet) == before
        del owner, result, facet
        gc.collect()
        assert ref() is None
    assert storage.current() == portable.current() == "initial"


@pytest.mark.parametrize("raw", ['{"local_base_url":"http://user:private@example.invalid"}',
                                 '{"remote_base_urls":["file:///tmp/fixture"]}',
                                 '{"model_name":"old","model_name":"new"}'])
def test_native_migrate_refuses_invalid_patch_without_declaration(stored_memory, native_module, monkeypatch, capsys, raw):
    from pal.memory.cli import run_memory_cli_async

    root, storage, patch = stored_memory
    old = storage.current()
    patch.write_text(raw)
    monkeypatch.setattr("pal.core.native_backend.select_native_module", lambda requested: native_module)
    args = _build_parser().parse_args(["memory", "embedding", "migrate", "--patch-file", str(patch),
                                       "--runtime-root", str(root), "--json"])
    assert asyncio.run(run_memory_cli_async(args)) == 2
    output = capsys.readouterr().out
    assert "private" not in output
    assert not migration.journal_path(root).exists() and storage.current() == old


@pytest.mark.parametrize("layout", ["generation", "monolithic"])
def test_native_upgrade_owns_provenance_declaration_and_resume(stored_memory, native_module, monkeypatch, layout):
    from pal.memory.native_catalogue import NativeMemoryCatalogueInitialization
    from pal.core.runtime_config import RuntimeConfig
    from pal.memory.service import MemoryService
    from pal.plugins.l3.sqlite_vec import SQLiteVecL3Plugin

    root, portable, _ = stored_memory
    before = (root / "config.toml").read_bytes()
    with closing(portable.open(read_only=True)) as source:
        repo = portable.candidate(source)
    try:
        provider = SQLiteVecL3Plugin(service=MemoryService(), repository=repo,
                                    embedding_provider=Embeddings(RuntimeConfig.load(root)))
        provider.prepare_generation(repo)
        assert provider.refresh_indexes()["refreshed"] == 2
        portable.publish_reindexed(repo, source_generation=portable.current(), profile=provider.migration_identity)
        repo.database.execute_sql("DELETE FROM memory_embedding_space")
        if layout == "monolithic":
            legacy_root = root / "legacy"
            legacy_root.mkdir()
            portable.snapshot(repo, legacy_root / "pal.sqlite3")
            (legacy_root / "config.toml").write_bytes(before)
    finally:
        repo.close()
    if layout == "monolithic":
        root = legacy_root
        portable = MemoryStorage(root)
        portable.migrate(root / "pal.sqlite3")
    storage = MemoryStorage(root, catalogue_initializer=NativeMemoryCatalogueInitialization(native_module))
    source = storage.current()
    original = Embeddings.embed_documents
    for name in ("_has_unidentified_embeddings", "_start", "_resume", "_config_text", "_target_config", "_identity"):
        monkeypatch.setattr(migration, name, lambda *args, **kwargs: pytest.fail("legacy migration owner invoked"))
    def unavailable(self, texts):
        raise RuntimeError("fixture embedding endpoint unavailable")
    monkeypatch.setattr(Embeddings, "embed_documents", unavailable)
    failed = migration.upgrade_legacy_embeddings(storage, root / "pal.sqlite3")
    assert failed["status"] == "error" and failed["native_receipt"]["declaration"] == 1
    assert storage.current() == source and (root / "config.toml").read_bytes() == before
    monkeypatch.setattr(Embeddings, "embed_documents", original)
    completed = migration.upgrade_legacy_embeddings(storage, root / "pal.sqlite3")
    assert completed["status"] == "ok"
    assert completed["state"]["candidate_generation"] == failed["state"]["candidate_generation"] == storage.current()
    assert (root / "config.toml").read_bytes() == before
    with closing(storage.open(read_only=True)) as repo:
        assert repo.inventory()["ready_embeddings"] == 2
    monkeypatch.setattr(migration, "build_ollama_embedding_provider_from_config", lambda *args: pytest.fail("provider opened for no-work upgrade"))
    assert migration.upgrade_legacy_embeddings(storage, root / "pal.sqlite3") is None


def test_native_second_migration_keeps_prior_run_and_source_pin(stored_memory, native_module, monkeypatch, capsys):
    from pal.memory.cli import run_memory_cli_async

    root, storage, patch = stored_memory
    initial = storage.current()
    storage.pin("reader")
    monkeypatch.setattr("pal.core.native_backend.select_native_module", lambda requested: native_module)
    args = _build_parser().parse_args(["memory", "embedding", "migrate", "--patch-file", str(patch),
                                       "--batch-size", "1", "--runtime-root", str(root), "--json"])
    assert asyncio.run(run_memory_cli_async(args)) == 0
    first = migration._read_journal(root)
    assert first["stage"] == "completed" and storage.current() == first["candidate_generation"]
    archive = root / "memory" / "embedding-migrations"
    first_record = archive / (first["run_id"] + ".json")
    first_backup = archive / (first["run_id"] + ".config-before.toml")
    retained = (first_record.read_bytes(), first_backup.read_bytes())
    patch.write_text(json.dumps({"model_name": "third", "model_revision": "v3"}))
    assert asyncio.run(run_memory_cli_async(args)) == 0
    second = migration._read_journal(root)
    assert second["stage"] == "completed" and second["run_id"] != first["run_id"]
    assert second["source_generation"] == first["candidate_generation"]
    assert second["config_before_digest"] == first["config_target_digest"]
    assert storage.current() == second["candidate_generation"] and storage.pinned("reader") == initial
    assert (first_record.read_bytes(), first_backup.read_bytes()) == retained
