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
