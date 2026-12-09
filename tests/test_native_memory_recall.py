"""Native recall owns query normalization and projection, not provider I/O."""
from __future__ import annotations

from typing import Any

import pytest

from pal.memory.capabilities import MemoryIntrospectionProvider
from pal.memory.contracts import L3RecallResult, MemoryQuery
from pal.memory.native_recall import NativeRecallPolicy
from pal.memory.recall import PortableRecallPolicy
from pal.memory.service import MemoryService
from pal.shared import IntrospectionCall
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def policy(native_module):
    if getattr(native_module, "MEMORY_RECALL_ENABLED", 0) != 1:
        pytest.skip("native recall requires the full history image")
    return NativeRecallPolicy(native_module)


@pytest.mark.parametrize("args", [
    {},
    {"provider_id": " explicit \u3000", "queries": ["a", "b"], "topic_scope": ["project"], "view": " ORIGIN "},
    {"task_id": "\u3000 task-1 \t", "mem_ref": " fact:a ", "kind": "fact", "limit": 2},
    {"task_id": "   ", "mem_ref": " ", "view": "not-a-view", "level": "cold"},
])
@pytest.mark.parametrize("hits,metadata", [
    ([], {}),
    ([{"mem_ref": " fact:a ", "summary": "  summary\n ", "search_text": "  raw\n "},
      {"document_id": "case:b", "rendered": "fallback"}, {"summary": "body only"}, {}],
     {"backend_error": "private detail", "lookup_status": "superseded", "successors": ["fact:next"], "opaque": 10**100}),
    ([], {"degraded": False, "error": [], "lookup_status": None}),
    ([{"document_id": "fact:n", "summary": 123, "search_text": " "}, {"summary": ""}], {"degraded_reason": "partial"}),
])
def test_native_recall_matches_portable(policy, args, hits, metadata):
    seen: list[tuple[str, MemoryQuery]] = []

    class Provider:
        def __init__(self, identity):
            self.provider_id = identity

        def recall(self, query):
            seen.append((provider_id, query))
            return L3RecallResult(hits=hits, metadata=metadata)

    def resolve(provider):
        nonlocal provider_id
        provider_id = provider
        return Provider(provider)

    provider_id = ""
    expected = PortableRecallPolicy().recall(args, "active", resolve)
    actual = policy.recall(args, "active", resolve)
    assert seen[0] == seen[1]
    assert actual == expected


def test_native_facade_does_not_enter_portable_projection(policy, monkeypatch):
    def forbidden(*args, **kwargs):
        raise AssertionError("portable owner invoked")

    monkeypatch.setattr(PortableRecallPolicy, "recall", forbidden)
    memory = MemoryService(recall_policy=policy)
    assert memory.l3_selector is not None
    assert memory.borrow_context().recall_policy is policy
    memory.l3_selector.resolver = lambda provider: type("Provider", (), {
        "provider_id": provider,
        "recall": lambda self, query: L3RecallResult(hits=[{"mem_ref": "fact:one", "summary": "hello"}])
    })()
    result = MemoryIntrospectionProvider(memory, None).recall(IntrospectionCall("recall_memory"))
    assert result.structured["hit_count"] == 1
    assert "[fact:one]: hello" in result.llm_text


def test_refusal_never_retries_or_falls_back(policy):
    requested = []

    def resolve(provider):
        requested.append(provider)
        raise ValueError("provider unavailable")

    with pytest.raises(RuntimeError, match="provider unavailable"):
        policy.recall({"provider_id": "missing"}, "active", resolve)
    assert requested == ["missing"]


def test_native_rejects_forged_provider_receipt(native_module, policy):
    owner = native_module.MemoryRecall(1)
    values = ("active", "", "", "", "", "", (), (), None, 5)
    code, structured, model, diagnostic = owner.recall(values, lambda query: (True, "other", "[]", "{}", ""))
    assert code != 0 and not structured and not model and "identity" in diagnostic


def test_native_recall_calls_actual_sqlite_provider_once(policy, tmp_path, monkeypatch):
    from pal.memory.contracts import L3CommitRequest
    from pal.memory.embedding import HashingEmbedder
    from pal.memory.repository import L3ProviderSelector
    from pal.memory.storage import MemoryStorage
    from pal.plugins.l3.sqlite_vec import SQLiteVecL3Plugin

    storage = MemoryStorage(tmp_path)
    storage.create_initial()
    repo = storage.open()
    memory = MemoryService(recall_policy=policy, l2_store=None)
    provider = SQLiteVecL3Plugin(service=memory, repository=repo, embedder=HashingEmbedder())
    memory.l3_selector = L3ProviderSelector(lambda name: provider, provider.provider_id)
    try:
        ref = provider.commit(L3CommitRequest(kind="fact", title="Pal architecture", summary="Native owner", search_text="Pal native owner source")).document_id
        real_recall = provider.recall
        requests = []
        replies = []

        def recall(query):
            requests.append(query)
            reply = real_recall(query)
            replies.append(reply)
            return reply

        monkeypatch.setattr(provider, "recall", recall)
        facade = MemoryIntrospectionProvider(memory, None)
        for args in ({"mem_ref": ref, "view": "origin"}, {"queries": ["Pal native owner"]},
                     {"mem_ref": ref, "task_id": "another-task"}):
            count = len(requests)
            result = facade.recall(IntrospectionCall("recall_memory", args))
            assert len(requests) == count + 1
            # Compare projection of the exact physical receipt, not a second
            # retrieval that would bump usage or refresh the index again.
            expected = PortableRecallPolicy().recall(args, provider.provider_id, lambda _: type("Captured", (), {
                "recall": lambda self, query: replies[-1]
            })())
            assert result == expected
        assert replies[0].metadata["lookup_status"] == "found"
        assert replies[-1].metadata["lookup_status"] == "not_in_scope"
    finally:
        repo.close()


def test_native_recall_matches_independent_legacy_checkout(policy):
    import json
    import os
    import subprocess
    import sys
    from dataclasses import asdict
    from pathlib import Path

    root = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not root:
        pytest.skip("pinned legacy checkout not configured")
    root = Path(root).resolve()
    inputs = {"args": {"task_id": " task-1 ", "mem_ref": " fact:a ", "view": "origin"},
              "hits": [{"mem_ref": "fact:a", "summary": "compact", "search_text": " original\n  "}, {}],
              "metadata": {"error": "private", "lookup_status": "found", "opaque": 10**100}}
    code = """
import json, sys
from dataclasses import asdict
from pal.memory.capabilities import MemoryIntrospectionProvider
from pal.memory.contracts import L3RecallResult
from pal.memory.service import MemoryService
from pal.shared import IntrospectionCall
data = json.load(sys.stdin)
seen = []
class Provider:
    def recall(self, query):
        seen.append(asdict(query))
        return L3RecallResult(hits=data["hits"], metadata=data["metadata"])
memory = MemoryService()
memory.l3_selector.resolver = lambda _: Provider()
result = MemoryIntrospectionProvider(memory, None).recall(IntrospectionCall("recall_memory", data["args"]))
print(json.dumps({"query": seen[0], "result": asdict(result)}))
"""
    env = {**os.environ, "PYTHONPATH": str(root / "src")}
    legacy = subprocess.run([sys.executable, "-c", code], cwd=root, env=env, input=json.dumps(inputs),
                            capture_output=True, text=True, check=True)
    expected = json.loads(legacy.stdout)
    seen = []

    class Provider:
        provider_id = "null_l3"

        def recall(self, query):
            seen.append(asdict(query))
            return L3RecallResult(hits=inputs["hits"], metadata=inputs["metadata"])

    result = policy.recall(inputs["args"], "null_l3", lambda _: Provider())
    assert {"query": seen[0], "result": asdict(result)} == expected


def test_native_recall_rejects_wrong_resolved_provider_before_effect(policy):
    class ForeignProvider:
        provider_id = "foreign"

        def recall(self, query):
            pytest.fail("wrong provider received recall query")

    with pytest.raises(RuntimeError, match="binding mismatch"):
        policy.recall({}, "active", lambda _: ForeignProvider())
