"""The actual resident binds the catalogue provider, not descriptor order."""
from __future__ import annotations

import asyncio
from contextlib import closing
import json
import signal
import sqlite3

import pytest

from pal.control.configuration import configuration_endpoint
from pal.foundation.sidecar import SidecarRpcClient, SidecarRpcError
from pal.memory.storage import MemoryStorage
from pal.memory.swap_store import SwapJob, SwapPhase, SwapStore
from tests.isolated_demo.developer.test_native_bundle_deployment import _build, _seed, provider, compact_gate  # noqa: F401
from tests.isolated_demo.developer.test_native_python_channel import _edge_environment, _language_registry, _native_image_args


@pytest.mark.parametrize("mode", ["sqlite", "contention", "alternate", "alternate-index", "alternate-recovery", "wrong-index-receipt", "index-binding-changed", "bad-binding-proof", "physical-binding-changed", "missing-repository", "missing", "duplicate", "invalid-id", "wrong-capability", "unmounted", "changed"])
def test_actual_declared_memory_provider_roster(tmp_path, provider, mode):
    url, model_calls = provider
    root = tmp_path / "runtime"
    db = _seed(root, url)
    with closing(sqlite3.connect(db)) as con, con:
        con.execute("DELETE FROM channel_endpoints")
        con.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                    ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0,
                     '{}', '{}', "created", "original", None))
    MemoryStorage(root).create_initial()
    catalogue = root / "memory/archive.sqlite3"
    indexed = mode in ("alternate-index", "alternate-recovery", "wrong-index-receipt", "index-binding-changed")
    committed = "fixture-alternate" if mode in ("alternate", "missing", "bad-binding-proof", "physical-binding-changed", "missing-repository") or indexed else "sqlite_vec_l3"
    if committed == "fixture-alternate":
        with closing(sqlite3.connect(catalogue)) as con, con:
            con.execute("UPDATE generation_bindings SET provider_id=? WHERE generation_id='initial'", (committed,))
    if indexed:
        profile = {"fixture": "alternate-index-v1"}
        with closing(sqlite3.connect(catalogue)) as con, con:
            con.execute("UPDATE generation_bindings SET profile_json=? WHERE generation_id='initial'", (json.dumps(profile),))
        with closing(sqlite3.connect(root / "memory/generations/initial/memory.sqlite3")) as con, con:
            con.execute("CREATE TABLE fixture_index(id INTEGER PRIMARY KEY, ready INTEGER NOT NULL)")
            con.executemany("INSERT INTO fixture_index VALUES (?, 0)", [(1,), (2,), (3,)])
        if mode == "alternate-recovery":
            SwapStore(MemoryStorage(root)).save(SwapJob("fixture-index-job", "sqlite_vec_l3", committed,
                "prior", "initial", phase=SwapPhase.COMMITTED, profile=profile))

    def pending():
        with closing(sqlite3.connect(root / "memory/generations/initial/memory.sqlite3")) as con, con:
            return con.execute("SELECT count(*) FROM fixture_index WHERE ready=0").fetchone()[0]

    registry = _language_registry(tmp_path / "language.json")
    declaration = json.loads(registry.read_text())
    active = {"provider": committed, "module": "tests.isolated_demo.developer.python_review_provider_fixture"}
    if committed == "fixture-alternate":
        active["module"] = "tests.isolated_demo.developer.memory_alternate_index_fixture"
    if indexed:
        active["index_refresh"] = True
    if mode == "bad-binding-proof":
        (root / "fixture-bad-binding-proof").touch()
    if mode == "physical-binding-changed":
        (root / "fixture-change-physical-binding").touch()
    if mode == "missing-repository":
        (root / "memory/generations/initial/memory.sqlite3").unlink()
    inactive_id = "sqlite_vec_l3" if committed == "fixture-alternate" else "fixture-alternate"
    # If lookup or registration eagerly imports every declaration this
    # process cannot start. The actual selection is deliberately last.
    inactive = {"provider": inactive_id, "module": "missing_unselected_memory_fixture"}
    reviews = [inactive, active]
    if mode == "missing":
        reviews = [inactive]
    elif mode == "duplicate":
        reviews = [inactive, active, active]
    elif mode == "invalid-id":
        reviews = [{**inactive, "provider": "invalid provider"}, active]
    elif mode == "wrong-capability":
        reviews = [inactive, {**active, "index_refresh": True}]
    if mode == "unmounted":
        declaration.update(schema=1)
        # A channel declaration that is unused by the configured socket.
        declaration["providers"][0]["module"] = "missing_unselected_channel_fixture"
    else:
        declaration.update(schema=3, providers=[], review_providers=reviews)
    registry.write_text(json.dumps(declaration))

    async def run():
        proc = await asyncio.create_subprocess_exec(*_native_image_args(_build(), root, registry),
            stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=_edge_environment())
        stderr = asyncio.create_task(proc.stderr.read())
        try:
            first = json.loads(await asyncio.wait_for(proc.stdout.readline(), 60))
            if mode in ("duplicate", "invalid-id", "wrong-capability", "missing", "bad-binding-proof", "physical-binding-changed", "missing-repository"):
                assert first["event"] == "error", first
                assert first["stage"] == ("review_provider_binding" if mode in ("missing", "bad-binding-proof", "physical-binding-changed", "missing-repository") else "review_provider_open" if mode == "wrong-capability" else "physical_language_registry"), first
                assert await asyncio.wait_for(proc.wait(), 15) != 0
                return
            assert first["event"] == "ready" and first["review_provider_bound"] == (mode != "unmounted"), first
            client = SidecarRpcClient(configuration_endpoint(root), request_timeout_seconds=5)
            if mode == "contention":
                # The recovery writer may still be publishing when ready is
                # observed. Both reads below use the real inspection lane.
                with closing(sqlite3.connect(catalogue)) as writer:
                    writer.execute("PRAGMA locking_mode=EXCLUSIVE")
                    writer.execute("BEGIN EXCLUSIVE")
                    with pytest.raises(SidecarRpcError) as busy:
                        await client.request("memory.providers", {})
                    assert busy.value.payload["details"]["sqlite"] & 255 == sqlite3.SQLITE_BUSY
                    pending_read = asyncio.create_task(client.request("memory.providers", {}))
                    await asyncio.sleep(.05)
                    writer.rollback()
                result = await pending_read
            else:
                result = await client.request("memory.providers", {})
            ids = [committed] if mode == "unmounted" else sorted([inactive_id, committed])
            assert result["state"] == {"active_provider_id": None if mode == "unmounted" else committed,
                "committed_provider_id": committed, "items": [
                    {"provider_id": item, "mounted": mode != "unmounted" and item == committed} for item in ids]}
            if mode == "alternate-index":
                assert pending() == 3
                with pytest.raises(SidecarRpcError, match="Invalid index refresh arguments"):
                    await client.request("memory.refresh-indexes", {"name": inactive_id, "limit": 1})
                assert pending() == 3
                result = await client.request("memory.refresh-indexes", {"name": committed, "limit": 2})
                assert result["state"] == {"provider_id": committed, "refreshed": 2, "vector_available": False, "pending": 1}
                assert pending() == 1
            if mode in ("wrong-index-receipt", "index-binding-changed"):
                (root / ("fixture-wrong-index-receipt" if mode == "wrong-index-receipt" else "fixture-change-index-binding")).touch()
                with pytest.raises(SidecarRpcError, match="binding or receipt changed") as refusal:
                    await client.request("memory.refresh-indexes", {"name": committed, "limit": 1})
                assert refusal.value.payload["details"]["extent"] == 2
                assert pending() == 2  # effect happened; do not claim not_applied
                if mode == "index-binding-changed":
                    with pytest.raises(SidecarRpcError, match="provider generation changed") as refused:
                        await client.request("memory.refresh-indexes", {"name": committed, "limit": 1})
                    assert refused.value.payload["details"]["extent"] == 0
                    assert pending() == 2
            if mode == "alternate-recovery":
                async with asyncio.timeout(10):
                    while SwapStore(MemoryStorage(root)).load("fixture-index-job").phase != SwapPhase.COMPLETE:
                        await asyncio.sleep(.02)
                assert pending() == 0
                status = await client.request("memory.swap-status", {"job_id": "fixture-index-job"})
                assert status["state"]["active_provider_id"] == committed
                assert status["state"]["indexes_ready"]
            if mode == "alternate":
                # Generic catalogue observation does not assert the SQLite
                # inventory capability for a different physical provider.
                with pytest.raises(SidecarRpcError):
                    await client.request("memory.inspect", {})
                with pytest.raises(SidecarRpcError):
                    await client.request("memory.refresh-indexes", {})
            if mode == "changed":
                with closing(sqlite3.connect(catalogue)) as con, con:
                    con.execute("UPDATE generation_bindings SET provider_id=? WHERE generation_id='initial'", (inactive_id,))
                changed = await client.request("memory.providers", {})
                assert changed["state"] == {"active_provider_id": None,
                    "committed_provider_id": inactive_id, "items": [{"provider_id": item, "mounted": False} for item in ids]}
            proc.send_signal(signal.SIGTERM)
            assert await asyncio.wait_for(proc.wait(), 15) == 0, await stderr
        finally:
            if proc.returncode is None:
                proc.terminate()
                await asyncio.wait_for(proc.wait(), 15)
            await stderr
    asyncio.run(run())
    assert not model_calls
