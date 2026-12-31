"""A controlled peer, never an elapsed startup time, opens the test gate."""
import json
import os
import time
from pathlib import Path

import pytest

from tests.native_service_fixture import installed_services
from tests.test_native_channel_management import _providers
from tests.test_native_plugin_management import plugin_inspector  # noqa: F401
from tests.test_native_sidecar_host import install, _send_socket_turn


def wait_until(path: Path, timeout=5):
    until = time.monotonic() + timeout
    while not path.exists():
        assert time.monotonic() < until, path
        time.sleep(.01)


@pytest.mark.parametrize("device", ["resident", "channel", "both"])
def test_socket_serves_while_optional_start_is_held(tmp_path, device):
    release = tmp_path / "release"
    markers = []

    def configure(root, db):
        if device != "channel":
            install(root, {"residency": "resident"})
            path = root / "plugins/community/fixture/sidecar.py"
            markers.append(root / "connecting")
            path.write_text(f"""
import time
from pathlib import Path
Path({str(markers[-1])!r}).touch()
until = time.monotonic() + 8
while not Path({str(release)!r}).exists() and time.monotonic() < until:
    time.sleep(.02)
Path({str(root/'finished-tool')!r}).touch()
raise SystemExit(17)
""")
        if device != "resident":
            _providers(root, db)
            path = next(root.rglob("native_physical.py"))
            markers.append(root / "starting")
            path.write_text(path.read_text().replace('self.trace("start")', '''
        self.trace("start")
        if self.binding.endpoint == "first":
            (self.root / "starting").touch()
            until = asyncio.get_running_loop().time() + 8
            while not (self.root / "release").exists() and asyncio.get_running_loop().time() < until:
                await asyncio.sleep(.02)
            (self.root / "finished").touch()
'''))

    with installed_services(tmp_path, "http://127.0.0.1:1", channel_fixture=configure, wait_devices=False):
        try:
            for marker in markers:
                wait_until(marker)
            assert _send_socket_turn(tmp_path / "pal.sock", "/status")[-1]["type"] == "done"
            assert not (tmp_path / "finished").exists()
            assert not (tmp_path / "finished-tool").exists()
        finally:
            release.touch()
        if device != "resident":
            wait_until(tmp_path / "finished")


def test_reload_does_not_hold_recovery_socket(plugin_inspector):
    """Stopping the old device may await IO. A different socket still gets replies."""
    from concurrent.futures import ThreadPoolExecutor

    root, url, invoke, _ = plugin_inspector
    gate = root / "continue-stop"

    def configure(root, db):
        _providers(root, db)
        path = next(root.rglob("native_physical.py"))
        path.write_text(path.read_text().replace('self.trace("stop")', '''
        self.trace("stop")
        if self.binding.endpoint == "first":
            (self.root / "stopping").touch()
            until = asyncio.get_running_loop().time() + 8
            while not (self.root / "continue-stop").exists() and asyncio.get_running_loop().time() < until:
                await asyncio.sleep(.02)
            (self.root / "stopped").touch()
'''))

    with installed_services(root, url, "checklist", management=True, channel_fixture=configure):
        with ThreadPoolExecutor(max_workers=1) as executor:
            change = executor.submit(invoke, "manage_plugin", name="fixture-provider", operation="reload")
            try:
                wait_until(root / "stopping")
                status = _send_socket_turn(root / "pal.sock", "/status", "during-stop")
                assert status[-1]["type"] == "done", status
                assert not change.done() and not (root / "stopped").exists()
            finally:
                gate.touch()
            assert '"status":"ok"' in change.result(timeout=12)
        assert (root / "stopped").exists()


def test_handshake_failure_is_inspectable_and_repairable(plugin_inspector):
    root, url, invoke, _ = plugin_inspector
    path = root / "plugins/community/fixture/sidecar.py"
    backup = root / "working-fixture.py"

    def configure(root, _db):
        install(root, {"residency": "resident"})
        path.rename(backup)
        path.write_text("raise SystemExit(17)\n")

    with installed_services(root, url, channel_fixture=configure):
        failed = json.loads(invoke("inspect_plugin", name="fixture"))
        assert not failed["attached"] and "handshake" in failed["load_error"], failed
        assert "invalid_route" in invoke("echo", value="pid")
        backup.replace(path)
        assert '"status":"ok"' in invoke("manage_plugin", name="fixture", operation="attach")
        repaired = json.loads(invoke("inspect_plugin", name="fixture"))
        assert repaired["attached"] and not repaired.get("load_error"), repaired
        assert "child=" in invoke("echo", value="pid")


def test_detach_cancels_unpublished_service(plugin_inspector):
    root, url, invoke, _ = plugin_inspector

    def configure(root, _db):
        install(root, {"residency": "resident"})
        path = root / "plugins/community/fixture/sidecar.py"
        path.write_text(f"""
import time
from pathlib import Path
Path({str(root/'handshake')!r}).touch()
time.sleep(10)
Path({str(root/'late')!r}).touch()
""")

    with installed_services(root, url, channel_fixture=configure, wait_devices=False):
        wait_until(root / "handshake")
        result = invoke("manage_plugin", name="fixture", operation="detach")
        assert '"status":"ok"' in result and '"attached":false' in result
        assert not (root / "late").exists()
        assert '"attached":false' in invoke("inspect_plugin", name="fixture")
        assert "invalid_route" in invoke("echo", value="pid")


def test_ready_peer_can_publish_while_another_is_connecting(plugin_inspector):
    from tests.native_service_fixture import ServiceDiagnostics

    root, url, invoke, _ = plugin_inspector
    gate = root / "finish-slow"
    log = ServiceDiagnostics()

    def configure(root, db):
        _providers(root, db)
        install(root, {"residency": "resident"})
        path = next(root.rglob("native_physical.py"))
        path.write_text(path.read_text().replace('self.trace("start")', '''
        self.trace("start")
        (self.root / "waiting").touch()
        until = asyncio.get_running_loop().time() + 8
        while not (self.root / "finish-slow").exists() and asyncio.get_running_loop().time() < until:
            await asyncio.sleep(.02)
        (self.root / "ran").touch()
'''))

    with installed_services(root, url, channel_fixture=configure, live_diagnostics=log, wait_devices=False):
        try:
            wait_until(root / "waiting")
            log.wait("plugin fixture initial registered", deadline=time.monotonic() + 5)
            assert "child=" in invoke("echo", value="pid")
            assert not (root / "ran").exists()
        finally:
            gate.touch()
        log.wait(" registered", deadline=time.monotonic() + 5)


@pytest.mark.parametrize("device", ["resident", "channel"])
def test_shutdown_reaps_unpublished_child(tmp_path, device):
    def configure(root, db):
        if device == "channel":
            _providers(root, db)
            path = next(root.rglob("native_physical.py"))
            path.write_text(path.read_text().replace('self.trace("start")', '''
        import os
        self.trace("start")
        (self.root / "blocked").write_text(str(os.getpid()))
        await asyncio.sleep(12)
        (self.root / "completed").touch()
'''))
            return
        install(root, {"residency": "resident"})
        path = root / "plugins/community/fixture/sidecar.py"
        path.write_text(f"""
import os
import time
from pathlib import Path
Path({str(root / 'blocked')!r}).write_text(str(os.getpid()))
time.sleep(12)
Path({str(root / 'completed')!r}).touch()
""")

    with installed_services(tmp_path, "http://127.0.0.1:1", channel_fixture=configure, wait_devices=False):
        wait_until(tmp_path / "blocked")
        child = int((tmp_path / "blocked").read_text())
    assert not (tmp_path / "completed").exists()
    with pytest.raises(ProcessLookupError):
        os.kill(child, 0)
