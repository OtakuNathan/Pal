"""Physical mutation effects, using real private SQLite generations."""
import json

import pytest

from pal.memory.embedding import HashingEmbedder
from pal.memory.storage import MemoryStorage
from pal.plugins.l3 import native_review_facade as facet


PROVIDER = "sqlite_vec_l3"
EMBEDDING = ("", "", "", "", "", (), 1.0, 1.0, 0.0)
WRITE = {"mutation_id": "turn:call:remember_memory", "kind": "fact", "title": "One", "summary": "First", "search_text": "First"}


@pytest.fixture
def invoke(tmp_path, monkeypatch):
    generation = MemoryStorage(tmp_path).create_initial()
    monkeypatch.setattr(facet, "build_ollama_embedding_provider_from_config", lambda _: HashingEmbedder())

    def run(kind, payload, identity=PROVIDER, selected=generation):
        return facet.mutation_facet(str(tmp_path), selected, (kind, identity, json.dumps(payload)), EMBEDDING)

    return run


def test_mutation_replay_replacement_and_forget_proof(invoke, tmp_path):
    created = invoke(0, WRITE)
    assert created[:3] == (0, PROVIDER, "ok")
    ref = created[3]
    assert ref.startswith("fact:")
    assert json.loads(invoke(0, WRITE)[5])["replayed"]
    assert invoke(0, dict(WRITE, summary="different"))[2] == "conflict"
    update = {"document_id": ref, "mutation_id": "turn:update:update_memory", "summary": "Second", "search_text": "Second"}
    replaced = invoke(1, update)
    assert replaced[:3] == (0, PROVIDER, "ok") and replaced[3] != ref
    assert invoke(1, update)[3] == replaced[3]
    assert invoke(2, replaced[3])[:4] == (0, PROVIDER, "ready", replaced[3])
    assert invoke(3, [ref, replaced[3]])[0] == 1
    storage = MemoryStorage(tmp_path)
    repo = storage.open()
    try:
        assert repo.get_document(replaced[3])["summary"] == "Second"
        refs = storage.forget(repo, replaced[3])
        assert refs == {ref, replaced[3]}
    finally:
        repo.close()
    assert invoke(3, sorted(refs))[:3] == (0, PROVIDER, "ok")
    assert invoke(0, WRITE)[2] == "not_found"


def test_mutation_refusal_before_submission(invoke):
    assert invoke(0, WRITE, selected="stale")[0] == 1
    assert invoke(0, WRITE, identity="wrong")[0] == 1
    assert invoke(0, dict(WRITE, mutation_id=None))[0] == 1
    assert invoke(3, [False])[0] == 1
    assert invoke(7, WRITE)[0] == 1
    assert "replayed" not in json.loads(invoke(0, WRITE)[5])


def test_mutation_preserves_known_commit_on_result_failure(invoke, monkeypatch):
    def broken_result(value):
        raise ValueError("private details")

    with monkeypatch.context() as patch:
        patch.setattr(facet, "encode_json_value", broken_result)
        assert invoke(0, WRITE) == (3, PROVIDER, "", "", "", "")
    assert json.loads(invoke(0, WRITE)[5])["replayed"]


def test_mutation_preserves_uncertainty_on_provider_failure(invoke, monkeypatch):
    def broken_commit(self, request):
        raise RuntimeError("private details")

    monkeypatch.setattr(facet.SQLiteVecL3Plugin, "commit", broken_commit)
    assert invoke(0, WRITE) == (2, PROVIDER, "", "", "", "")


def test_no_mutation_provision_or_symlink_catalog(tmp_path):
    memory = tmp_path / "memory"
    memory.mkdir()
    request = (0, PROVIDER, json.dumps(WRITE))
    assert facet.mutation_facet(str(tmp_path), "initial", request, EMBEDDING)[0] == 1
    assert not list(memory.iterdir())
    generation = MemoryStorage(tmp_path).create_initial()
    catalogue = memory / "archive.sqlite3"
    target = catalogue.rename(memory / "other.sqlite3")
    catalogue.symlink_to(target)
    assert facet.mutation_facet(str(tmp_path), generation, request, EMBEDDING)[0] == 1
