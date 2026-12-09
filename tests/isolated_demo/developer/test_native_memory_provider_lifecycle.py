"""Live human-only Memory provider lifecycle on the actual common resident."""
from __future__ import annotations

import asyncio
from contextlib import closing
import fcntl
import json
import os
from pathlib import Path
import sys
import signal
import sqlite3

import pytest

from pal.control.configuration import configuration_endpoint
from pal.foundation.sidecar import SidecarRpcClient, SidecarRpcError
from pal.memory.storage import MemoryStorage
from tests.isolated_demo.developer.test_native_bundle_deployment import _build, _seed, provider, compact_gate  # noqa: F401
from tests.isolated_demo.developer.test_native_python_channel import _edge_environment, _language_registry, _native_image_args


@pytest.mark.parametrize("mode", ["normal", "refused", "false-ready", "changed-attach", "changed-detach", "missing", "shutdown"])
def test_actual_live_memory_provider_lifecycle(tmp_path, provider, mode):
    url, calls = provider
    root = tmp_path / "runtime"
    database = _seed(root, url)
    with closing(sqlite3.connect(database)) as con, con:
        con.execute("DELETE FROM channel_endpoints")
        con.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                    ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0,
                     '{}', '{}', "created", "original", None))
    storage = MemoryStorage(root)
    storage.create_initial()
    primary, alternate = "sqlite_vec_l3", "fixture-alternate"
    registry = _language_registry(tmp_path / "language.json")
    descriptor = json.loads(registry.read_text())
    descriptor.update(schema=3, providers=[], review_providers=[
        {"provider": primary, "module": "pal.plugins.l3.native_review_facade"},
        {"provider": alternate, "module": "missing_unselected_memory_fixture" if mode == "missing"
         else "tests.isolated_demo.developer.memory_alternate_index_fixture", "index_refresh": True},
    ])
    registry.write_text(json.dumps(descriptor))
    marker = {"refused": "fixture-refuse-mount", "false-ready": "fixture-false-ready",
              "changed-attach": "fixture-change-mount-binding", "shutdown": "fixture-hold-mount"}.get(mode)
    if marker:
        (root / marker).touch()

    def select(provider_id):
        with storage.connection(write=True) as db:
            db.execute("UPDATE generation_bindings SET provider_id=? WHERE generation_id='initial'", (provider_id,))

    def observations():
        log = root / "fixture-mount-observations"
        return log.read_text().splitlines() if log.exists() else []

    async def run():
        build = _build()
        proc = await asyncio.create_subprocess_exec(*_native_image_args(build, root, registry),
            stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=_edge_environment())
        stderr = asyncio.create_task(proc.stderr.read())
        try:
            first = json.loads(await asyncio.wait_for(proc.stdout.readline(), 60))
            assert first["event"] == "ready" and first["review_provider_bound"], first
            client = SidecarRpcClient(configuration_endpoint(root), request_timeout_seconds=15)
            async def roster(mounted, active=primary):
                state = (await client.request("memory.providers", {}))["state"]
                assert state == {"active_provider_id": active, "committed_provider_id": storage.active_provider_id(),
                    "items": [{"provider_id": alternate, "mounted": mounted},
                              {"provider_id": primary, "mounted": active == primary}]}, state
            async def attach(name=alternate):
                return await client.request("memory.attach", {"name": name})
            async def detach(name=alternate):
                return await client.request("memory.detach", {"name": name})
            def result(name, mounted):
                return {"status": "ok", "activation": "live", "state": {"provider_id": name, "mounted": mounted}}

            assert observations() == []
            await roster(False)
            with pytest.raises(SidecarRpcError, match="managed memory swap"):
                await detach(primary)
            assert await attach(primary) == result(primary, True)
            for params in ({}, {"name": ""}, {"name": "invalid provider"}, {"name": alternate, "unrelated": True}):
                with pytest.raises(SidecarRpcError, match="Memory provider name"):
                    await client.request("memory.attach", params)
            with pytest.raises(SidecarRpcError, match="Unknown or unavailable"):
                await attach("absent")
            if mode == "shutdown":
                admitted = asyncio.create_task(attach())
                async with asyncio.timeout(10):
                    while not (root / "fixture-entered-mount").exists():
                        await asyncio.sleep(.01)
                proc.send_signal(signal.SIGTERM)
                await asyncio.sleep(.2)
                assert proc.returncode is None
                with (root / "packages/.runtime.lock").open("a") as lock:
                    with pytest.raises(BlockingIOError):
                        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                (root / "fixture-release-mount").touch()
                assert await asyncio.wait_for(proc.wait(), 15) == 0, await stderr
                await asyncio.gather(admitted, return_exceptions=True)
                with (root / "packages/.runtime.lock").open("a") as lock:
                    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                assert observations() == ["unbound"]
                return
            if mode in ("refused", "false-ready", "changed-attach", "missing"):
                with pytest.raises(SidecarRpcError, match="attachment refused|attachment|binding|declaration open refused") as refusal:
                    await attach()
                assert refusal.value.payload["details"]["extent"] == 0
                if mode == "changed-attach":
                    await roster(False, None)
                    select(primary)
                await roster(False)
                if mode == "missing":
                    assert observations() == []
                    assert await detach() == result(alternate, False)
                    proc.send_signal(signal.SIGTERM)
                    assert await asyncio.wait_for(proc.wait(), 15) == 0, await stderr
                    return
                (root / marker).unlink()
                assert observations() == ["unbound"]
            if mode == "normal":
                cli = await asyncio.create_subprocess_exec(str(build / "pal-native"), "memory", "attach", alternate,
                    "--runtime-root", str(root), "--json", stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=_edge_environment())
                out, err = await asyncio.wait_for(cli.communicate(), 10)
                assert cli.returncode == 0 and json.loads(out) == result(alternate, True), (out, err)
            else:
                assert await attach() == result(alternate, True)
            await roster(True)
            count = len(observations())
            assert await attach() == result(alternate, True)
            assert len(observations()) == count
            with pytest.raises(SidecarRpcError):
                await client.request("memory.refresh-indexes", {"name": alternate})
            if mode == "changed-detach":
                select(alternate)
                with pytest.raises(SidecarRpcError, match="binding changed"):
                    await detach()
                await roster(False, None)
                with pytest.raises(SidecarRpcError, match="binding observation refused"):
                    await attach(primary)
                select(primary)
                assert await attach(primary) == result(primary, True)
                await roster(True)
            if mode == "normal":
                env = dict(os.environ)
                legacy = env.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
                if legacy:
                    env["PYTHONPATH"] = str(Path(legacy) / "src")
                cli = await asyncio.create_subprocess_exec(sys.executable, "-m", "pal.main", "memory", "detach",
                    alternate, "--runtime-root", str(root), "--json",
                    stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=env)
                out, err = await asyncio.wait_for(cli.communicate(), 15)
                assert cli.returncode == 0 and json.loads(out) == result(alternate, False), (out, err)
            else:
                assert await detach() == result(alternate, False)
            assert await detach() == result(alternate, False)
            await roster(False)
            assert await attach() == result(alternate, True)
            assert len(observations()) == count + 1
            await roster(True)
            assert storage.committed_binding() == ("initial", primary)
            # Shutdown joins and retires both the bound factory and the
            # separately attached but unbound declaration.
            proc.send_signal(signal.SIGTERM)
            assert await asyncio.wait_for(proc.wait(), 15) == 0, await stderr
        finally:
            (root / "fixture-release-mount").touch()
            if proc.returncode is None:
                proc.terminate()
                await asyncio.wait_for(proc.wait(), 15)
            await stderr
    asyncio.run(run())
    assert not calls
