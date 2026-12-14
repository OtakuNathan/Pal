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


@pytest.mark.parametrize("mode", ["normal", "refused", "false-ready", "changed-attach", "changed-detach", "missing", "shutdown", "missing-image", "wrong-image"])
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
        env = _edge_environment()
        if mode in ("missing-image", "wrong-image"):
            import shutil

            private = tmp_path / "private"
            private.mkdir()
            for item in build.iterdir():
                if item.is_file() and item.name != "sqlite_vec_l3.so" and (item.name == "pal-native" or ".so" in item.name or ".dylib" in item.name):
                    shutil.copy2(item, private / item.name, follow_symlinks=False)
            if mode == "wrong-image":
                shutil.copyfile(next(build.glob("libpal_native_python_channel_image.*")), private / "sqlite_vec_l3.so")
            # A build-tree executable may have an absolute RUNPATH. Resolve
            # its model host from the private bundle under test as well.
            env["DYLD_LIBRARY_PATH" if sys.platform == "darwin" else "LD_LIBRARY_PATH"] = str(private)
            build = private
        proc = await asyncio.create_subprocess_exec(*_native_image_args(build, root, registry),
            stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=env)
        stderr = asyncio.create_task(proc.stderr.read())
        try:
            if mode in ("missing-image", "wrong-image"):
                assert await asyncio.wait_for(proc.wait(), 15) != 0
                assert b"Memory provider image unavailable or incompatible: sqlite_vec_l3.so" in await stderr
                assert storage.committed_binding() == ("initial", primary)
                return
            first = json.loads(await asyncio.wait_for(proc.stdout.readline(), 60))
            assert first["event"] == "ready" and first["review_provider_bound"], first
            if sys.platform == "linux":
                assert str((build / "sqlite_vec_l3.so").resolve()) in Path(f"/proc/{proc.pid}/maps").read_text()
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


@pytest.mark.parametrize("mode", ["new", "shutdown", "replaced-lease"])
def test_installed_memory_registration_observed_on_actual_attach(tmp_path, provider, mode):
    import shutil
    from tests.isolated_demo.developer.test_native_python_channel import _installed_language_args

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
    primary_manifest = root / "plugins/_builtin/sqlite_vec_l3/plugin.toml"
    primary_manifest.parent.mkdir(parents=True)
    checkout = Path(__file__).resolve().parents[3]
    shutil.copyfile(checkout / "python/pal/plugins_builtin/sqlite_vec_l3/plugin.toml", primary_manifest)
    primary_source = primary_manifest.read_text()
    alternate_manifest = root / "plugins/community/fixture-alternate/plugin.toml"
    alternate_manifest.parent.mkdir(parents=True)

    def publish(*, enabled=True, version="1.0.0", module="tests.isolated_demo.developer.memory_alternate_index_fixture"):
        # Private fixture simulates the result of an already authorized
        # package publication, not a new package-install procedure.
        text = (
            'plugin_id="fixture-alternate"\nentrypoint="not_an_importable_legacy_entrypoint"\n'
            f'version={json.dumps(version)}\nlifecycle_protocol="raii.v1"\nmodule_id="l3.fixture-alternate"\n'
            f'enabled_by_default={str(enabled).lower()}\nrequires_ports=["memory:memory"]\n'
            f'[native_memory]\nprovider="fixture-alternate"\nmodule={json.dumps(module)}\nindex_refresh=true\n'
        )
        temp = alternate_manifest.with_suffix(".pending")
        temp.write_text(text)
        temp.replace(alternate_manifest)

    def observations():
        path = root / "fixture-mount-observations"
        return path.read_text().splitlines() if path.exists() else []

    async def run():
        proc = await asyncio.create_subprocess_exec(*_installed_language_args(_build(), root),
            stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=_edge_environment())
        stderr = asyncio.create_task(proc.stderr.read())
        try:
            ready = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
            assert ready["event"] == "ready" and ready["review_provider_bound"], ready
            client = SidecarRpcClient(configuration_endpoint(root), request_timeout_seconds=15)

            async def roster(expected):
                state = (await client.request("memory.providers", {}))["state"]
                assert state["items"] == [{"provider_id": name, "mounted": value} for name, value in expected], state
                assert state["active_provider_id"] == primary
                inventory = (await client.request("plugins.inspect", {}))["state"]
                assert inventory["declaration_scope"] == "startup_snapshot"
                assert [item["plugin_id"] for item in inventory["declarations"]] == [primary]
                import tomllib
                current = {item["plugin_id"]: item for item in inventory["current"]["declarations"]}
                assert inventory["current"]["declaration_scope"] == "joined_read"
                assert set(current) == ({primary, alternate} if alternate_manifest.exists() else {primary})
                for name, path in ((primary, primary_manifest), (alternate, alternate_manifest)):
                    if path.exists():
                        declared = tomllib.loads(path.read_text())
                        assert current[name]["version"] == declared["version"]
                        assert current[name]["enabled"] is declared.get("enabled_by_default", True)
                bindings = {item["provider"]: item for item in inventory["native_bindings"]}
                assert set(bindings) == {name for name, mounted in expected if mounted}
                for name, item in bindings.items():
                    assert item["plugin_id"] == name and item["version"] == ("0.1.1" if name == primary else "1.0.0")
                    assert item["facet"] == "memory_review" and item["mount"] > 0
                    assert item["selected"] is (name == primary)

            async def attach(name=alternate):
                return await client.request("memory.attach", {"name": name})

            async def detach():
                return await client.request("memory.detach", {"name": alternate})

            await roster([(primary, True)])
            with pytest.raises(SidecarRpcError, match="inspect takes no arguments"):
                await client.request("plugins.inspect", {"operation": "load"})
            with pytest.raises(SidecarRpcError, match="Unknown or unavailable"):
                await attach()
            assert observations() == []
            publish(enabled=False)
            with pytest.raises(SidecarRpcError, match="Unknown or unavailable"):
                await attach()
            assert observations() == []
            await roster([(primary, True)])
            publish()

            if mode == "replaced-lease":
                lock = root / "packages/.runtime.lock"
                old = lock.with_suffix(".old")
                lock.rename(old)
                lock.touch()
                try:
                    with pytest.raises(SidecarRpcError, match="root admission changed"):
                        await attach()
                    assert observations() == []
                finally:
                    old.replace(lock)
            elif mode == "shutdown":
                (root / "fixture-hold-mount").touch()
                pending = asyncio.create_task(attach())
                async with asyncio.timeout(10):
                    while not (root / "fixture-entered-mount").exists():
                        await asyncio.sleep(.01)
                proc.send_signal(signal.SIGTERM)
                await asyncio.sleep(.15)
                assert proc.returncode is None
                with (root / "packages/.runtime.lock").open("a") as lock:
                    with pytest.raises(BlockingIOError):
                        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                (root / "fixture-release-mount").touch()
                assert await asyncio.wait_for(proc.wait(), 15) == 0, await stderr
                await asyncio.gather(pending, return_exceptions=True)
                assert observations() == ["unbound"]
                return
            else:
                # A newly declared provider is actually imported only now.
                assert (await attach())["state"] == {"provider_id": alternate, "mounted": True}
                assert observations() == ["unbound"]
                await roster([(alternate, True), (primary, True)])
                assert (await attach())["state"]["mounted"]
                assert observations() == ["unbound"]

                # A changed mounted identity is not silently republished.
                publish(version="2.0.0")
                with pytest.raises(SidecarRpcError, match="lineage changed"):
                    await attach(primary)
                await roster([(alternate, True), (primary, True)])
                # Existing factory retirement is still possible.
                assert not (await detach())["state"]["mounted"]
                with pytest.raises(SidecarRpcError, match="lineage changed"):
                    await attach()
                assert observations() == ["unbound"]

                publish()
                assert (await attach())["state"]["mounted"]
                assert observations() == ["unbound", "unbound"]
                alternate_manifest.unlink()
                with pytest.raises(SidecarRpcError, match="mounted provider missing"):
                    await attach(primary)
                assert not (await detach())["state"]["mounted"]
                with pytest.raises(SidecarRpcError, match="Unknown or unavailable"):
                    await attach()
                await roster([(primary, True)])
                # The removed declaration's exact module lineage remains
                # pinned until the actual interpreter image retires.
                publish(version="2.0.0")
                with pytest.raises(SidecarRpcError, match="lineage changed"):
                    await attach()
                publish()
                assert (await attach())["state"]["mounted"]
                assert observations() == ["unbound", "unbound", "unbound"]
                primary_manifest.write_text(primary_source.replace('version = "0.1.1"', 'version = "9.9.9"'))
                with pytest.raises(SidecarRpcError, match="lineage changed"):
                    await attach()
                primary_manifest.write_text(primary_source)
                await roster([(alternate, True), (primary, True)])
            assert storage.committed_binding() == ("initial", primary)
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
