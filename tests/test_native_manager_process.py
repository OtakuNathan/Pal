"""Real libuv process ownership in the installed plugin service adapter."""
import os
from pathlib import Path
import signal
import subprocess
import sys

import pytest

from pal.foundation.manager_process import ManagerProcess, confirm_manager, launch_manager


@pytest.fixture
def language(monkeypatch):
    if prefix := os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX"):
        root = Path(prefix) / "lib/pal-native"
    elif build := os.environ.get("PAL_NATIVE_MODEL_BUILD"):
        root = Path(build)
    else:
        pytest.skip("requires the native plugin Manager image")
    monkeypatch.setattr(sys, "_pal_language_image", str(root.absolute() / "libpal_native_python_channel_image.so"), raising=False)
    monkeypatch.setattr(subprocess, "Popen", lambda *a, **kw: pytest.fail("used a Python process owner"))


def test_owned_manager_confirms_only_its_child(language):
    owner = launch_manager([sys.executable, "-I", "-c", "import time; time.sleep(60)"], env={}, start_new_session=True)
    try:
        assert isinstance(owner, ManagerProcess)
        assert os.getpgid(owner.pid) == owner.pid
        with pytest.raises(ProcessLookupError):
            confirm_manager(owner, os.getpid())
        confirm_manager(owner, owner.pid)
        with pytest.raises(subprocess.TimeoutExpired):
            owner.wait(timeout=.01)
        assert owner.poll() is None
        owner.terminate()
        assert owner.wait(timeout=5) == -signal.SIGTERM
        assert owner.poll() == -signal.SIGTERM
        with pytest.raises(ProcessLookupError):
            confirm_manager(owner, owner.pid)
        with pytest.raises(ChildProcessError):
            os.waitpid(owner.pid, os.WNOHANG)
    finally:
        if owner.poll() is None:
            owner.kill()
            owner.wait(timeout=5)


def test_manager_exits_do_not_cross_attachments(language):
    owners = [launch_manager([sys.executable, "-I", "-c", f"raise SystemExit({n})"], env={}, start_new_session=True)
              for n in (7, 21, 42)]
    assert [child.wait(timeout=5) for child in reversed(owners)] == [42, 21, 7]


def test_manager_launch_rejection_has_no_fallback(language, tmp_path, monkeypatch):
    with pytest.raises(FileNotFoundError):
        launch_manager([str(tmp_path / "missing")], env={}, start_new_session=True)
    monkeypatch.setattr(sys, "_pal_language_image", str(tmp_path / "language.so"))
    with pytest.raises(ImportError, match="Manager process image"):
        launch_manager([sys.executable], env={}, start_new_session=True)


@pytest.mark.skipif(sys.platform != "linux", reason="verifies fixture child ownership via procfs")
@pytest.mark.parametrize("plugin", ["lsp", "mcp", "bunshin"])
def test_installed_idle_manager_recovery(plugin):
    import select
    import tempfile
    import time

    from pal.foundation.sidecar import SidecarRpcError
    from pal.lsp.ipc import LspManagerClient
    from pal.mcp.ipc import McpManagerClient
    from pal.bunshin.ipc import BunshinManagerClient
    from tests.native_service_fixture import installed_services
    from tests.isolated_demo.developer.test_native_active_tools import (
        _start_model_server, _tool_calls_reply, _text_reply, _send_socket_turn, _message_texts,
    )

    requests = []

    def respond(request):
        requests.append(request)
        if len(requests) % 2:
            return _tool_calls_reply(f"status{len(requests)}", [(f"status{len(requests)}", "call_tool", {"alias": "inspect_lsp_status", "arguments": {}})])
        return _text_reply(f"final{len(requests)}", "LSP checked.")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            client = {"lsp": LspManagerClient, "mcp": McpManagerClient, "bunshin": BunshinManagerClient}[plugin](root / "sidecars" / plugin, request_timeout_seconds=1)
            with installed_services(root, url, plugin, management=True) as proc:
                # A second real crash must retain the backoff even though
                # the replacement has a new process and catalogue generation.
                for delay in ((1, 5) if plugin == "lsp" else (1,)):
                    pid = client.health_sync()["manager_pid"]
                    parents = Path(f"/proc/{pid}/status").read_text().splitlines()
                    service = int(next(line.split()[1] for line in parents if line.startswith("PPid:")))
                    assert service != proc.pid
                    assert f"PPid:\t{proc.pid}" in Path(f"/proc/{service}/status").read_text().splitlines()
                    start = time.monotonic()
                    def wait_receipt(expected):
                        evidence = b""
                        while f"plugin {plugin} attachment {expected}".encode() not in evidence:
                            remaining = start + delay + 10 - time.monotonic()
                            assert remaining > 0 and select.select([proc.stderr], [], [], remaining)[0], evidence[-1800:]
                            chunk = os.read(proc.stderr.fileno(), 4096)
                            assert chunk, evidence[-1800:]
                            evidence += chunk

                    os.kill(pid, signal.SIGKILL)
                    if delay == 5:
                        wait_receipt("exited, retry delay 5000 ms")
                        _send_socket_turn(root / "pal.sock", "Check LSP during recovery.")
                        assert len(requests) == 2
                        failure = _message_texts(requests[1])
                        assert "provider_unavailable" in failure and "not_started" in failure, failure[-650:]
                    while time.monotonic() - start < delay + 10:
                        assert proc.poll() is None
                        time.sleep(0.1)
                        try:
                            replacement = client.health_sync()["manager_pid"]
                        except (SidecarRpcError, OSError):
                            continue
                        if replacement != pid:
                            break
                    else:
                        pytest.fail("idle Manager was not replaced")
                    assert time.monotonic() - start >= delay
                    # A health reply can precede publication of the new
                    # routes. Wait for the owner's generation receipt.
                    wait_receipt("restored")
                    assert len(requests) == (2 if delay == 5 else 0) and not Path(f"/proc/{pid}").exists()
                if plugin == "lsp":
                    frames = _send_socket_turn(root / "pal.sock", "Check LSP after recovery.")
                    assert "LSP checked." in "".join(f.get("text") or "" for f in frames), frames
                    assert len(requests) == 4
                    assert "LSP host status:" in _message_texts(requests[-1]), _message_texts(requests[-1])[-650:]
                    assert all(request["tools"] == requests[0]["tools"] for request in requests)
                assert client.health_sync()["manager_pid"] == replacement
            assert not Path(f"/proc/{replacement}").exists()
    finally:
        server.shutdown()
        server.server_close()

@pytest.mark.skipif(sys.platform != "linux", reason="counts loop descriptors through procfs")
def test_reaped_manager_handles_retain_only_status(language):
    instances = []
    fds = Path("/proc/self/fd")
    for _ in range(6):
        instance = launch_manager([sys.executable, "-I", "-c", "pass"], env={}, start_new_session=True)
        assert instance.wait(timeout=5) == 0
        instances.append(instance)
        if len(instances) == 1:
            baseline = len(list(fds.iterdir()))
    assert all(instance.poll() == 0 for instance in instances)
    assert len(list(fds.iterdir())) == baseline
