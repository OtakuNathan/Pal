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
from pal.memory.repository import serialize_vector
items = list(db.execute_sql("SELECT embedding_id FROM memory_embeddings ORDER BY document_id"))
assert len(items) == 3
for (key,), vector in zip(items, [[1.,0.],[0.,1.],[0.,-1.]]):
    provider.repository.upsert_vector_blob(embedding_id=key,vector_blob=serialize_vector(vector),dimension=2,
                                            profile=provider.migration_identity)
    provider.repository.mark_embedding_ready(embedding_id=key, norm=1.0)
assert db.execute_sql("SELECT 1 FROM sqlite_master WHERE name LIKE 'memory_vec_idx_2_%'").fetchone()
provider._binding_read_only = True
provider._sync_embedding_access()
provider._embedding_health = lambda: {"healthy": True}
cases = []
for text,topic,vector in [("清单","",[]),("n","",[]),("","ALPHA",[]),("beta","alpha",[1.,0.]),
                          ("unknown","",[]),("查看清单进度","other",[0.,1.]),("beta","",[1.])]:
    provider._vector_candidates = lambda *args, **kwargs: {} if not vector else SQLiteVecL3Plugin._vector_candidates(provider,*args,**kwargs)
    provider.embedding_provider.embed_query = lambda *args: vector
    query=MemoryQuery(queries=[text] if text else [],topic_scope=[topic] if topic else [],limit=5)
    reply=provider.recall(query)
    cases.append([[text,"","","",topic,json.dumps(vector)],reply.hits,reply.metadata])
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


def test_native_mutation_legacy_round_trip(tmp_path):
    from pal.shared.text_search import archive_terms_facet
    root = tmp_path / "private"
    root.mkdir()
    image = _build() / "sqlite_vec_l3.so"
    binary = tmp_path / "writer"
    core = Path(__file__).resolve().parents[3] / "experiments/native_core"
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-fno-exceptions", "-I", core / "bootstrap",
                    Path(__file__).with_name("sqlite_review_image_driver.cpp"), "-ldl", "-o", binary], check=True)
    dto = dict(kind="fact", mutation_id="id1", title="Title", summary="body", topics=["Foo  bar", "foo bar"],
               payload={"nested": {"second": 4, "first": True}})
    setup = SEED.split("for name in")[0]
    legacy = _legacy(root, setup + """
from dataclasses import asdict
print(json.dumps(asdict(provider.commit(L3CommitRequest(**json.load(sys.stdin))))))
provider.close()
""", dto)
    dbpath = root / "memory/generations/initial/memory.sqlite3"

    def run(dto, operation="remember", tokens="", code=0):
        out = subprocess.run([binary, image, root, "initial", "--mutate", operation, json.dumps(dto), ""],
                             timeout=10, input=tokens, text=True, capture_output=True)
        assert out.returncode == code, (out.stdout, out.stderr)
        if not code:
            status, ref, hit, meta = out.stdout.splitlines()[-4:]
            return status, ref, json.loads(hit), json.loads(meta)

    assert run(dto) == ("ok", legacy["document_id"], legacy["hit"], {"replayed": True})
    assert run(dict(dto, title="other"))[0] == "conflict"
    assert run(dict(dto, mutation_id="id2"))[1] == legacy["document_id"]
    case = dict(kind="case", title="记录", summary="新的记录", situation_text="when", task_text="task",
                action_text="act", result_text="done", mutation_id="id3", payload={"event_id": "a"})
    tokens = archive_terms_facet(json.dumps(["记录", "新的记录", "新的记录"]))
    run(case, tokens="invalid", code=8)
    with closing(sqlite3.connect(dbpath)) as db:
        assert not db.execute("SELECT 1 FROM memory_cases").fetchone()
        assert not db.execute("SELECT 1 FROM memory_mutations WHERE mutation_id='id3'").fetchone()
    status, ref, hit, meta = run(case, tokens=tokens)
    assert status == "ok" and meta == {"index_status": "pending"}
    assert run(dict(case, mutation_id="id4"), tokens=tokens)[1] == ref
    unbound = dict(case, payload={}, mutation_id="id5")
    assert run(unbound, tokens=tokens)[1] != run(dict(unbound, mutation_id="id6"), tokens=tokens)[1]
    replay = _legacy(root, setup.replace("storage.create_initial()", "") + """
from dataclasses import asdict
print(json.dumps(asdict(provider.commit(L3CommitRequest(**json.load(sys.stdin))))))
provider.close()
""", case)
    assert replay["metadata"] == {"replayed": True} and replay["hit"] == hit
    patch = dict(document_id=ref, mutation_id="id7", summary="replaced", search_text="replaced")
    status, replacement, _, _ = run(patch, "update", archive_terms_facet(json.dumps(["记录"])))
    assert status == "ok" and replacement != ref
    assert run(patch, "update")[3] == {"replayed": True}
    assert run(dict(patch, mutation_id="id8"), "update")[3] == {"successors": [replacement]}
    with closing(sqlite3.connect(dbpath)) as db:
        revision = json.loads(db.execute("SELECT document_json FROM memory_revisions WHERE document_id=?", (ref,)).fetchone()[0])
        assert revision.pop("original_index")[0]["metadata"]["document_id"] == ref
        assert revision == hit
    empty = tmp_path / "empty"
    empty.mkdir()
    _legacy(empty, SEED.split("provider = SQLiteVecL3Plugin")[0] + 'print("true")', {})
    root = empty
    assert run(dto)[0] == "ok"
    with closing(sqlite3.connect(empty / "memory/archive.sqlite3")) as catalog:
        profile = json.loads(catalog.execute("SELECT profile_json FROM generation_bindings").fetchone()[0])
        assert profile["model_name"] == "bge-m3"
    with closing(sqlite3.connect(empty / "memory/generations/initial/memory.sqlite3")) as db, db:
        assert json.loads(db.execute("SELECT profile_json FROM memory_embedding_space").fetchone()[0]) == profile
        db.execute("DELETE FROM memory_embedding_space")
    run(dict(dto, mutation_id="orphan"), code=8)
