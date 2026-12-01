"""Actual Portal rank parity against the existing Python discovery policy."""
from __future__ import annotations

from dataclasses import replace
import random
from types import SimpleNamespace

import pytest

from pal.execution.discovery_terms import search_domain_catalog, tool_search_terms
from pal.execution.native_catalog import native_catalog_factory
from pal.execution.runtime import ExecutionRuntime
from pal.execution.tool_registry import ToolRegistryGeneration
from pal.execution.search_rank_contract import RankQuery
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture(scope="module")
def authored_catalog():
    from scripts.benchmark_full_discovery import build_catalog
    _, _, cases, generations = build_catalog()
    return cases, generations


@pytest.fixture
def factory(native_module):
    if not getattr(native_module, "EXECUTION_RANK_ENABLED", False):
        pytest.skip("native rank capability required")
    return native_catalog_factory(native_module, rank=True)


def _pair(factory, records):
    portable = replace(ToolRegistryGeneration.empty(), search_records=records)
    catalog = factory(0, records, {}, {alias: {"alias": alias} for alias in records}, search_domain_catalog(records))
    native = replace(portable, search_records=catalog.search_records, catalog=catalog)
    return portable, native


@pytest.mark.parametrize("group", ["resident_union", "role_union"])
def test_authored_catalog_full_query_parity(factory, authored_catalog, group):
    cases, generations = authored_catalog
    records = generations[group].search_records
    portable, native = _pair(factory, records)
    queries = []
    for case in cases:
        if case["group"] != group:
            continue
        alias, domain, purpose = case["alias"], case["domain"], case["purpose"]
        row = records[alias]
        queries.extend((
            {"query": alias}, {"query": alias.upper(), "top_k": 5, "facets": True},
            {"query": alias, "domain": domain}, {"query": purpose, "domain": domain},
            {"query": purpose}, {"query": alias.replace("_", " "), "top_k": 3},
            {"query": alias, "namespace": "not-present", "facets": True},
        ))
        for phrase in row.get("search_intents", ()):
            queries.extend(({"query": phrase}, {"query": phrase, "domain": domain}))
        for rule in row.get("search_term_rules", ()):
            for term in rule["terms"]:
                queries.extend(({"query": term}, {"query": f"{rule['requires_any'][0]} {term}"}))
    queries.extend({"domain": domain, "facets": True} for domain in search_domain_catalog(records))
    queries.extend((
        {"query": ""}, {"query": "你好世界"}, {"query": "run remote unknown service"},
        {"query": "read not update file"}, {"query": "list plugnis", "domain": "plugin"},
        {"query": "inspect conection", "domain": "llm"},
        {"query": "inspect browser", "domain": "not-present"},
        {"query": "read file", "tags": ["not-mounted"]},
    ))
    rng = random.Random(20261201)
    aliases = sorted(records)
    for _ in range(200):
        alias = rng.choice(aliases)
        row = records[alias]
        terms = list(tool_search_terms(row["purpose"]))
        rng.shuffle(terms)
        query = " ".join(terms[:rng.randint(1, min(5, len(terms)))]) if terms else alias
        if rng.randrange(3) == 0:
            query += " " + rng.choice(("current", "not", "local", "unknown", "remote"))
        args = {"query": query, "facets": bool(rng.randrange(2))}
        if rng.randrange(2):
            args["domain"] = row["domain"]
        if rng.randrange(3) == 0:
            args["namespace"] = row["namespace"]
        if rng.randrange(3) == 0:
            args["top_k"] = rng.randint(1, 5)
        queries.append(args)
    for args in queries:
        expected = ExecutionRuntime._search_generation(portable, args)
        actual = ExecutionRuntime._search_generation(native, args)
        assert actual == expected, (group, args)
        if not args.get("domain"):
            assert ExecutionRuntime._search_keywords(native, args) == ExecutionRuntime._search_keywords(portable, args), (group, args)


def test_native_rank_never_calls_portable_policy(factory, monkeypatch):
    import pal.execution.runtime as runtime_module
    import pal.execution.domain_search as domain_module
    records = {
        "inspect_fixture": {
            "alias": "inspect_fixture", "domain": "fixture", "namespace": "introspection",
            "family": "fixture", "module_id": "fixture", "tags": [],
            "purpose": "Inspect diagnostic status of a fixture.",
            "search_terms": ("diagnostic", "status"), "search_objects": ("status",),
            "search_auxiliary_terms": ("diagnostic",), "search_intents": (),
        }
    }
    portable, native = _pair(factory, records)
    args = [
        {"query": "inspect_fixture"}, {"query": "diagnostic status"},
        {"query": "diangostic", "domain": "fixture"}, {"query": "unknown"},
        {"domain": "fixture"}, {"query": "status", "domain": "fixture"},
    ]
    expected = [ExecutionRuntime._search_generation(portable, arg) for arg in args]

    def unavailable(*a, **k):
        pytest.fail("native ranking called portable policy")

    for name in ("purpose_relevance", "query_vocabulary", "fuzzy_query_matches", "retrieval_candidates",
                 "partial_query_match", "purpose_action_evidence"):
        monkeypatch.setattr(runtime_module, name, unavailable)
    monkeypatch.setattr(domain_module, "_rank", unavailable)
    monkeypatch.setattr(domain_module, "_document", unavailable)
    assert native.catalog is not None and native.catalog.ranker is not None
    assert "search_terms" not in native.catalog.lexical_records["inspect_fixture"]
    assert [ExecutionRuntime._search_generation(native, arg) for arg in args] == expected
    with pytest.raises(RuntimeError, match="refused"):
        native.catalog.ranker.keywords(RankQuery("x", "x", "", (), ("x",), ("not-mounted",)))


def test_rank_capability_absence_is_not_fallback():
    with pytest.raises(RuntimeError, match="rank-enabled"):
        native_catalog_factory(SimpleNamespace(EXECUTION_CATALOG_ENABLED=1, ExecutionCatalog=lambda _: None), rank=True)
