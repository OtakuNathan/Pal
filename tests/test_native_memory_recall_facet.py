"""The independent resident's physical recall edge cannot select a generation."""
import json

import pytest

from pal.memory.storage import MemoryStorage
from pal.plugins.l3 import native_review_facade as facet


PROVIDER = "sqlite_vec_l3"
REQUEST = (PROVIDER, "fact:missing", "warm", "", "summary", "", (), (), None, 5)
EMBEDDING = ("", "", "", "", "", (), 1.0, 1.0, 0.0)


def test_read_exact_does_not_claim_an_embedding_identity(tmp_path):
    storage = MemoryStorage(tmp_path)
    generation = storage.create_initial()
    before = storage.generation_profile(generation)
    ok, provider, hits, metadata, diagnostic = facet.recall_facet(str(tmp_path), generation, REQUEST, EMBEDDING)
    assert ok and provider == PROVIDER and not diagnostic
    assert json.loads(hits) == []
    assert json.loads(metadata)["lookup_status"] == "not_found"
    assert storage.generation_profile(generation) == before


@pytest.mark.parametrize("generation,provider", [("", PROVIDER), ("stale", PROVIDER), ("initial", "other")])
def test_wrong_binding_never_opens_the_store(tmp_path, monkeypatch, generation, provider):
    MemoryStorage(tmp_path).create_initial()
    monkeypatch.setattr(MemoryStorage, "open", lambda *_a, **_k: pytest.fail("opened an unselected store"))
    result = facet.recall_facet(str(tmp_path), generation, (provider, *REQUEST[1:]), EMBEDDING)
    assert result[:4] == (False, provider, "", "") and result[-1]


def test_no_provision_on_read(tmp_path):
    assert not facet.recall_facet(str(tmp_path), "initial", REQUEST, EMBEDDING)[0]
    assert not list(tmp_path.iterdir())


def test_stale_result_cannot_escape_after_switch(tmp_path, monkeypatch):
    storage = MemoryStorage(tmp_path)
    generation = storage.create_initial()
    original = facet.SQLiteVecL3Plugin.recall
    called = []

    def switch(self, query):
        assert self.repository.read_only
        result = original(self, query)
        with storage.connection(write=True) as db:
            db.execute("UPDATE generation_bindings SET provider_id = 'other'")
        called.append(True)
        return result

    monkeypatch.setattr(facet.SQLiteVecL3Plugin, "recall", switch)
    reply = facet.recall_facet(str(tmp_path), generation, REQUEST, EMBEDDING)
    assert called and reply[:4] == (False, PROVIDER, "", "") and reply[-1]


def test_recall_query_reads_published_fact_without_usage_writes(tmp_path, monkeypatch):
    from pal.memory.contracts import L3CommitRequest
    from pal.memory.embedding import HashingEmbedder

    storage = MemoryStorage(tmp_path)
    generation = storage.create_initial()
    embedder = HashingEmbedder()
    writer = facet.SQLiteVecL3Plugin(
        service=facet._ProjectionWithoutL2(), repository=storage.open(), embedder=embedder,
    )
    try:
        ref = writer.commit(L3CommitRequest(
            kind="fact", title="Pal architecture", summary="Native owner", search_text="Pal native owner source",
        )).document_id
        before = writer.repository.get_document(ref)
    finally:
        writer.close()
    monkeypatch.setattr(facet, "build_ollama_embedding_provider_from_config", lambda _: embedder)
    query = (PROVIDER, "", "warm", "", "summary", "", ("Pal native owner",), (), "fact", 5)
    ok, provider, hits, metadata, diagnostic = facet.recall_facet(str(tmp_path), generation, query, EMBEDDING)
    assert ok and provider == PROVIDER and not diagnostic
    assert [item["document_id"] for item in json.loads(hits)] == [ref]
    reader = storage.open(generation, read_only=True)
    try:
        assert reader.get_document(ref) == before
    finally:
        reader.close()
