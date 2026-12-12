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
