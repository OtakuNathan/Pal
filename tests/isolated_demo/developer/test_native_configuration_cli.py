"""The standalone human configuration CLI uses only its closed local contract."""
import contextlib
import errno
import fcntl
import json
import os
import socket
import subprocess
import threading

import msgpack
import pytest

from tests.isolated_demo.developer.test_native_identity_inspect import _native, _create, _seed


def _command(app, root, group="identity", operation="show", timeout="2"):
    command = [str(app), group, operation, "--runtime-root", str(root), "--json",
               "--timeout-seconds", timeout]
    if os.environ.get("PAL_NATIVE_IDENTITY_MEMCHECK") == "1":
        command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                   "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *command]
    return command


def _run(app, root, *args, **kwargs):
    result = subprocess.run(_command(app, root, *args, **kwargs), capture_output=True, text=True, timeout=30)
    assert result.returncode != 99, result.stderr
    return result.returncode, json.loads(result.stdout)


@contextlib.contextmanager
def _busy(root, legacy=False):
    if legacy:
        packages = root / "packages"
        packages.mkdir(exist_ok=True)
        fd = os.open(packages / ".runtime.lock", os.O_WRONLY | os.O_CREAT, 0o600)
    else:
        fd = os.open(root, os.O_RDONLY | os.O_DIRECTORY)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        yield
    finally:
        os.close(fd)


def _runtime(root):
    root.chmod(0o700)
    db = root / "pal.sqlite3"
    _create(db)
    _seed(db)
    return db


def _socket(root):
    directory = root / "data" / "control"
    directory.mkdir(parents=True)
    return directory / "config.sock"


def _read_exact(peer, size):
    chunks = bytearray()
    while len(chunks) < size:
        chunk = peer.recv(size - len(chunks))
        if not chunk:
            raise EOFError("truncated local configuration request")
        chunks.extend(chunk)
    return bytes(chunks)


def _frame(value):
    body = msgpack.packb(value, use_bin_type=True)
    return len(body).to_bytes(4, "big") + body


@pytest.mark.parametrize("group,operation", [("identity", "refresh"), ("control", "status"), ("plugins", "inspect")])
def test_offline_resident_only_configuration_refuses(tmp_path, group, operation):
    app = _native()
    db = _runtime(tmp_path)
    before = db.read_bytes()
    code, result = _run(app, tmp_path, group, operation)
    assert code == 2 and result["outcome"] == "not_submitted"
    assert ("requires a running installed Native resident" if group == "plugins" else "requires a running Pal") in result["error"]
    assert db.read_bytes() == before
    with _busy(tmp_path), _busy(tmp_path, legacy=True):
        pass


@pytest.mark.parametrize("kind", ["missing", "regular", "symlink", "insecure"])
def test_busy_configuration_never_falls_back_to_persisted_identity(tmp_path, kind):
    app = _native()
    db = _runtime(tmp_path)
    before = db.read_bytes()
    path = _socket(tmp_path)
    with contextlib.ExitStack() as lifetime:
        if kind == "regular":
            path.write_text("preserve fixture")
        elif kind == "symlink":
            path.symlink_to(db)
        elif kind == "insecure":
            sock = lifetime.enter_context(socket.socket(socket.AF_UNIX, socket.SOCK_STREAM))
            sock.bind(str(path))
            sock.listen()
            path.chmod(0o666)
        with _busy(tmp_path):
            code, result = _run(app, tmp_path)
        assert code == 2 and result["stage"] == "configuration_socket"
        assert result["outcome"] == "not_submitted"
        assert db.read_bytes() == before
        if kind == "regular":
            assert path.read_text() == "preserve fixture"
        elif kind == "symlink":
            assert path.is_symlink()


@pytest.mark.parametrize("case", ["show", "refresh", "status", "owner_refused", "wrong_id", "partial", "oversize", "malformed", "timeout"])
def test_local_configuration_receipt_contract(tmp_path, case):
    app = _native()
    db = _runtime(tmp_path)
    before = db.read_bytes()
    path = _socket(tmp_path)
    operation = ("control", "status") if case == "status" else ("identity", "show" if case == "show" else "refresh")
    expected_method = {"show": "identity.inspect", "refresh": "identity.refresh", "status": "control.inspect"}[operation[1]]
    state = {"status": "ok", "activation": "live", "state": {"value": 2**63 + 9, "name": "茶"}}
    calls, failures = [], []
    release = threading.Event()

    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as listener, _busy(tmp_path, legacy=case == "status"):
        listener.bind(str(path))
        path.chmod(0o600)
        listener.listen()
        listener.settimeout(5)

        def serve():
            try:
                peer, _ = listener.accept()
                with peer:
                    peer.settimeout(8)
                    count = int.from_bytes(_read_exact(peer, 4), "big")
                    request = msgpack.unpackb(_read_exact(peer, count), raw=False)
                    calls.append(request)
                    reply = {"type": "response", "id": request["id"], "ok": True, "result": state}
                    if case == "timeout":
                        assert release.wait(15)
                    elif case == "owner_refused":
                        reply = {"type": "response", "id": request["id"], "ok": False,
                                 "error": {"kind": "sidecar", "message": "identity fixture refused",
                                           "details": {"projection_available": True}}}
                        peer.sendall(_frame(reply))
                    elif case == "wrong_id":
                        peer.sendall(_frame({**reply, "id": "different"}))
                    elif case == "partial":
                        peer.sendall(_frame(reply)[:7])
                    elif case == "oversize":
                        peer.sendall((16 * 1024 * 1024 + 1).to_bytes(4, "big"))
                    elif case == "malformed":
                        peer.sendall(b"\x00\x00\x00\x01\xc1")
                    else:
                        wire = _frame(reply)
                        # Framing must be correct even with separate small writes.
                        for start in range(0, len(wire), 3):
                            peer.sendall(wire[start:start + 3])
            except BaseException as exc:
                failures.append(exc)

        worker = threading.Thread(target=serve)
        worker.start()
        try:
            timeout = "0.3" if case == "timeout" else "5"
            code, result = _run(app, tmp_path, *operation, timeout=timeout)
        finally:
            release.set()
            worker.join(16)
        assert not worker.is_alive() and not failures
        assert len(calls) == 1
        assert calls[0] == {"type": "request", "id": calls[0]["id"], "method": expected_method, "params": {}}
        assert isinstance(calls[0]["id"], str) and calls[0]["id"]
        listener.setblocking(False)
        with pytest.raises(BlockingIOError):
            listener.accept()

    if case in {"show", "refresh", "status"}:
        assert code == 0 and result == state
    elif case == "owner_refused":
        assert code == 2 and result["error"] == "identity fixture refused"
        assert result["owner_error"]["details"]["projection_available"]
    else:
        assert code == 2 and result["outcome"] == "unknown"
        assert "no storage fallback" in result["recovery"]
        assert result["stage"] == {"wrong_id": "reply_correlation", "partial": "reply_body",
                                   "oversize": "reply_size", "malformed": "reply_decode", "timeout": "reply_header"}[case]
        if case == "timeout":
            assert result["system"] == errno.ETIMEDOUT
    assert db.read_bytes() == before


@pytest.mark.parametrize("timeout", ["0", "-1", "nan", "inf", "4294967296", "not-a-number"])
def test_configuration_timeout_input_refuses_before_acquiring_runtime(tmp_path, timeout):
    app = _native()
    db = _runtime(tmp_path)
    before = db.read_bytes()
    result = subprocess.run(_command(app, tmp_path, timeout=timeout), capture_output=True, text=True, timeout=30)
    assert result.returncode == 2 and "Usage:" in result.stderr
    assert not (tmp_path / "packages").exists() and db.read_bytes() == before


@pytest.mark.parametrize("kind", ["public_root", "symlink_directory"])
def test_local_configuration_requires_private_owner_namespace(tmp_path, kind):
    app = _native()
    db = _runtime(tmp_path)
    before = db.read_bytes()
    if kind == "public_root":
        tmp_path.chmod(0o755)
    else:
        elsewhere = tmp_path / "elsewhere"
        elsewhere.mkdir()
        (tmp_path / "data").symlink_to(elsewhere)
    with _busy(tmp_path):
        code, result = _run(app, tmp_path)
    assert code == 2 and result["outcome"] == "not_submitted"
    assert result["stage"] == {"public_root": "private_root", "symlink_directory": "configuration_directory"}[kind]
    assert db.read_bytes() == before
