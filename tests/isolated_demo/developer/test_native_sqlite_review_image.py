"""Read an independent legacy generation with no Python interpreter in the reader."""
from contextlib import closing
import json
import os
from pathlib import Path
import sqlite3
import subprocess

from tests.isolated_demo.developer.test_native_bundle_deployment import _build
from tests.isolated_demo.developer.test_native_memory_review_control import _legacy
from tests.isolated_demo.developer.test_native_memory_index_refresh import SEED


def test_sqlite_image_exact_legacy_parity(tmp_path):
    image = _build() / "sqlite_vec_l3.so"
    root = tmp_path / "private"
    root.mkdir()
    setup = SEED.split("for name in")[0] + """
from pal.memory.contracts import MemoryQuery
provider.service.project_l3_entries = lambda *a, **kw: None
for kind in ("fact", "case"):
    receipt = provider.commit(L3CommitRequest(kind=kind, scope="task", task_id="t1", title="title", summary="摘要",
        search_text=kind, topics=["zeta","Alpha"], payload={"x": [True, 2]}, situation_text="scenario",
        task_text="task", action_text="action", result_text="result"))
    assert receipt.status == "ok", receipt
refs = [kind+":"+next(iter(provider.repository.database.execute_sql(
    "SELECT "+kind+"_id FROM memory_"+kind+"s")))[0] for kind in ("fact", "case")]
cases = []
for ref in refs+["fact:absent"]:
    for task, scope, kind in [("t1", "task", ""), ("t2", "", ""), ("", "system", ""), ("", "", "fact")]:
        query = MemoryQuery(mem_ref=ref, task_id=task or None, scope=scope or None, kind=kind or None)
        reply = provider.recall(query)
        cases.append([[ref,task,scope,kind],reply.hits,reply.metadata])
provider.close()
print(json.dumps(cases))
"""
    cases = _legacy(root, setup, {})
    binary = tmp_path / "reader"
    core = Path(__file__).resolve().parents[3] / "experiments/native_core"
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-fno-exceptions", "-I", core / "bootstrap",
                    Path(__file__).with_name("sqlite_review_image_driver.cpp"), "-ldl", "-o", binary], check=True)
    for args, hits, metadata in cases:
        result = subprocess.run([binary, image, root, "initial", *args], text=True, capture_output=True,
                                check=True, timeout=5)
        assert list(map(json.loads, result.stdout.splitlines())) == [hits, metadata]
    args = cases[0][0]
    for generation in ("wrong", "../initial", ""):
        assert subprocess.run([binary, image, root, generation, *args], timeout=5).returncode == 7
    path = root / "memory/generations/initial/memory.sqlite3"
    with closing(sqlite3.connect(path)) as database, database:
        database.execute("DROP TABLE memory_batch_receipts")
    assert subprocess.run([binary, image, root, "initial", *args], timeout=5).returncode == 7


def test_sqlite_image_search_independent_legacy_ranking(tmp_path):
    from pal.shared.text_search import archive_terms_facet

    image = _build() / "sqlite_vec_l3.so"
    root = tmp_path / "private"
    root.mkdir()
    setup = SEED.split("for name in")[0] + """
from pal.memory.contracts import MemoryQuery
provider.service.record_l3_recall = lambda *a, **kw: None
provider.service.project_l3_entries = lambda *a, **kw: None
for title, summary, topic in [
    ("note", "查看清单进度", "alpha"), ("notes", "beta 清单", "alpha"), ("last", "another beta", "other")
]:
    receipt = provider.commit(L3CommitRequest(kind="fact", title=title, summary=summary, search_text=summary,
        topics=[topic], payload={"x": [True, 2]}))
    assert receipt.status == "ok", receipt
db=provider.repository.database
db.execute_sql("UPDATE memory_facts SET use_count=CASE title WHEN 'note' THEN 5 ELSE 2 END, updated_at=CASE title WHEN 'note' THEN '2026-01-02T01:01:00+00:00' ELSE '2026-01-01T00:00:00Z' END")
refs = ["fact:"+row[0] for row in db.execute_sql("SELECT fact_id FROM memory_facts ORDER BY title")]
provider._binding_read_only = True
provider._sync_embedding_access()
provider._embedding_health = lambda: {"healthy": True}
cases = []
for text,topic,scores in [("清单","",{}),("n","",{}),("","ALPHA",{}),("beta","alpha",{refs[0]:.25,refs[1]:.25}),
                          ("unknown","",{}),("查看清单进度","other",{refs[0]:.98,refs[2]:.1})]:
    provider._vector_candidates = lambda *args, **kwargs: scores
    query=MemoryQuery(queries=[text] if text else [],topic_scope=[topic] if topic else [],limit=5)
    reply=provider.recall(query)
    cases.append([[text,"","","",topic,json.dumps(scores)],reply.hits,reply.metadata])
provider.close()
print(json.dumps(cases))
"""
    cases = _legacy(root, setup, {})
    binary = tmp_path / "reader"
    core = Path(__file__).resolve().parents[3] / "experiments/native_core"
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-fno-exceptions", "-I", core / "bootstrap",
                    Path(__file__).with_name("sqlite_review_image_driver.cpp"), "-ldl", "-o", binary], check=True)
    for args, hits, metadata in cases:
        tokens = archive_terms_facet(json.dumps([args[0]]))
        result = subprocess.run([binary, image, root, "initial", *args], text=True, capture_output=True,
                                input=tokens, check=True, timeout=5)
        actual, evidence = map(json.loads, result.stdout.splitlines())
        assert evidence == metadata, (args, evidence, metadata)
        assert actual == hits, (args, actual, hits)
