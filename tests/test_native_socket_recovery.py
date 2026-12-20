"""Crash recovery must distinguish abandoned Unix socket names from live owners."""
from pathlib import Path
import socket
import tempfile

import pytest

from pal.plugins_builtin.native_service_guard import reclaim_manager_socket
from pal.plugins_builtin.native_tool_support import NativeToolMountError
from tests.native_service_fixture import installed_services


def bind(path: Path) -> socket.socket:
    path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    peer = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    peer.bind(str(path))
    path.chmod(0o600)
    return peer


@pytest.mark.parametrize("plugin", ["lsp", "mcp"])
def test_recover_only_refused_manager_socket(plugin):
    with tempfile.TemporaryDirectory(dir="/tmp") as name:
        root = Path(name)
        path = root / "data" / plugin / "manager.sock"
        port = path.with_suffix(".port")

        def recover():
            reclaim_manager_socket(root, plugin, path, port)

        with bind(path) as listener:
            listener.listen()
            with pytest.raises(NativeToolMountError):
                recover()
            assert path.is_socket()
        port.touch()
        with pytest.raises(NativeToolMountError):
            recover()
        port.unlink()
        recover()
        assert not path.exists()
        path.touch()
        with pytest.raises(NativeToolMountError):
            recover()
        path.unlink()
        path.symlink_to("missing")
        with pytest.raises(NativeToolMountError):
            recover()
        assert path.is_symlink()


def test_resident_recovers_crash_leftovers():
    with tempfile.TemporaryDirectory(dir="/tmp") as name:
        root = Path(name)
        paths = [root / path for path in (
            "pal.sock", "data/control/config.sock", "sidecars/lsp/data/lsp/manager.sock", "sidecars/mcp/data/mcp/manager.sock",
        )]
        (root / "sidecars").mkdir(mode=0o700)
        for name in ("lsp", "mcp"):
            (root / "sidecars" / name).mkdir(mode=0o700)
        for path in paths:
            bind(path).close()
        with installed_services(root, "http://127.0.0.1:1", "lsp", "mcp"):
            for path in paths:
                with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as probe:
                    probe.settimeout(2)
                    probe.connect(str(path))
        assert not any(path.exists() for path in paths)
