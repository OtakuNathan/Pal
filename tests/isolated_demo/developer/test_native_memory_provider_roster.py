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
from tests.isolated_demo.developer.test_native_bundle_deployment import _build, _seed, provider, compact_gate  # noqa: F401
from tests.isolated_demo.developer.test_native_python_channel import _edge_environment, _language_registry, _native_image_args


@pytest.mark.parametrize("mode", ["sqlite", "alternate", "missing", "duplicate", "invalid-id", "wrong-capability", "unmounted", "changed"])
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
    committed = "fixture-alternate" if mode in ("alternate", "missing") else "sqlite_vec_l3"
    if mode in ("alternate", "missing"):
        with closing(sqlite3.connect(catalogue)) as con, con:
            con.execute("UPDATE generation_bindings SET provider_id=? WHERE generation_id='initial'", (committed,))
    registry = _language_registry(tmp_path / "language.json")
    declaration = json.loads(registry.read_text())
    active = {"provider": committed, "module": "tests.isolated_demo.developer.python_review_provider_fixture"}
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
        reviews = [{**inactive, "index_refresh": True}, active]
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
            if mode in ("duplicate", "invalid-id", "wrong-capability", "missing"):
                assert first["event"] == "error", first
                assert first["stage"] == ("review_provider_binding" if mode == "missing" else "physical_language_registry"), first
                assert await asyncio.wait_for(proc.wait(), 15) != 0
                return
            assert first["event"] == "ready" and first["review_provider_bound"] == (mode != "unmounted"), first
            client = SidecarRpcClient(configuration_endpoint(root), request_timeout_seconds=5)
            result = await client.request("memory.providers", {})
            ids = [committed] if mode == "unmounted" else sorted([inactive_id, committed])
            assert result["state"] == {"active_provider_id": None if mode == "unmounted" else committed,
                "committed_provider_id": committed, "items": [
                    {"provider_id": item, "mounted": mode != "unmounted" and item == committed} for item in ids]}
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
