"""Fixed current-file custody, with no worker execution or provider traffic."""
from __future__ import annotations

import errno
import json
import os
from pathlib import Path
import stat
import subprocess

import pytest

from pal.bunshin.checkpoint import AgentSessionCheckpointError, seal_agent_session_checkpoint
from pal.bunshin.native_checkpoint import FileCode, FileExtent, NativeRoleCheckpointOpener, RoleCheckpointIOError
from tests.test_bunshin_checkpoint import _private_checkpoint
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def direct_driver():
    configured = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not configured:
        pytest.skip("native direct build not supplied")
    driver = Path(configured) / "native_role_checkpoint_auth_driver"
    assert driver.is_file()
    return driver


@pytest.fixture
def detached(tmp_path):
    origin = tmp_path / "origin"
    root = tmp_path / "root"
    root.mkdir()
    envelope = seal_agent_session_checkpoint(origin, _private_checkpoint())
    return root, envelope


def invoke(driver, operation, root, session, raw=None, *, limit=None):
    args = [str(driver), operation, str(root), session]
    if os.environ.get("PAL_NATIVE_ROLE_CURRENT_FILE_MEMCHECK") == "1" and limit is None:
        args = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                "--errors-for-leak-kinds=definite,indirect,possible", *args]
    before = None
    if limit is not None:
        import resource
        import signal

        def before():
            signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
            resource.setrlimit(resource.RLIMIT_FSIZE, (limit, limit))

    result = subprocess.run(args, input=None if raw is None else raw + "\n", text=True,
                            capture_output=True, timeout=30, preexec_fn=before)
    assert result.returncode == 0, result.stderr
    return json.loads(result.stdout)


def current(root):
    return root / "data/bunshin/checkpoints/session-1/current.json"


def test_native_current_file_direct_portal_parity_without_key(direct_driver, native_module, detached):
    root, envelope = detached
    raw = json.dumps(envelope, ensure_ascii=False, sort_keys=True)
    owner = native_module.RoleCheckpointAuthentication(4)
    assert invoke(direct_driver, "read", root, "session-1")["code"] == FileCode.ABSENT
    assert owner.read_current(str(root), "session-1")[0] == FileCode.ABSENT
    assert list(root.iterdir()) == []
    written = invoke(direct_driver, "publish", root, "session-1", raw)
    assert written["code"] == FileCode.OK and written["extent"] == FileExtent.COMMITTED and written["raw"] == ""
    assert current(root).read_text() == raw
    assert stat.S_IMODE(current(root).stat().st_mode) == 0o600
    assert stat.S_IMODE(current(root).parent.stat().st_mode) == 0o700
    assert owner.read_current(str(root), "session-1")[-1] == raw
    assert NativeRoleCheckpointOpener(native_module).read_current(root, "session-1") == envelope
    assert invoke(direct_driver, "read", root, "session-1")["raw"] == raw
    assert not (root / "data/security/runtime_state.key").exists()
    assert list(current(root).parent.iterdir()) == [current(root)]


@pytest.mark.parametrize("kind", ["dot", "dot-dot", "wrong-identity", "invalid-record", "directory-link", "file-link", "empty", "nonregular"])
def test_native_current_file_refuses_unbound_or_malformed_storage(direct_driver, detached, tmp_path, kind):
    root, envelope = detached
    raw = json.dumps(envelope)
    target = current(root)
    sentinel = tmp_path / "sentinel"
    sentinel.write_text("private sentinel")
    session = "session-1"
    if kind in {"dot", "dot-dot"}:
        session = "." if kind == "dot" else ".."
    elif kind == "wrong-identity":
        session = "different-session"
    elif kind == "invalid-record":
        raw = raw.replace('"sequence": 1', '"sequence": 1, "sequence": 1', 1)
    elif kind == "directory-link":
        target.parent.parent.mkdir(parents=True)
        outside = tmp_path / "outside"
        outside.mkdir()
        (outside / "current.json").write_text("private sentinel")
        target.parent.symlink_to(outside)
    elif kind in {"file-link", "empty", "nonregular"}:
        target.parent.mkdir(parents=True)
        if kind == "file-link":
            target.symlink_to(sentinel)
        elif kind == "empty":
            target.write_text("")
        else:
            target.mkdir()
    if kind == "empty":
        # Malformed read is distinct from absence. The authorized caller
        # must not interpret this existing record as a fresh checkpoint.
        observed = invoke(direct_driver, "read", root, session)
        assert observed["code"] == FileCode.INVALID_RECORD and observed["raw"] == ""
        assert target.read_text() == ""
    else:
        refused = invoke(direct_driver, "publish", root, session, raw)
        assert refused["code"] not in {FileCode.OK, FileCode.ABSENT}
        assert refused["extent"] == FileExtent.NOT_APPLIED and refused["raw"] == ""
        if kind in {"directory-link", "file-link", "nonregular", "dot", "dot-dot"}:
            observed = invoke(direct_driver, "read", root, session)
            assert observed["code"] not in {FileCode.OK, FileCode.ABSENT}
            assert observed["raw"] == ""
    assert sentinel.read_text() == "private sentinel"
    if kind == "directory-link":
        assert (target.parent / "current.json").read_text() == "private sentinel"
    if kind in {"dot", "dot-dot", "wrong-identity", "invalid-record"}:
        assert list(root.iterdir()) == []


@pytest.mark.skipif(os.name != "posix", reason="requires POSIX file size limit")
def test_native_current_file_write_failure_keeps_previous_record_and_removes_temp(direct_driver, detached):
    root, envelope = detached
    original = json.dumps(envelope)
    assert invoke(direct_driver, "publish", root, "session-1", original)["code"] == FileCode.OK
    envelope["metrics"]["large"] = "x" * 8000
    large = json.dumps(envelope)
    result = invoke(direct_driver, "publish", root, "session-1", large, limit=512)
    assert result["code"] == FileCode.IO and result["system"] == errno.EFBIG
    assert result["extent"] == FileExtent.NOT_APPLIED and result["cleanup"] == 0
    assert current(root).read_text() == original
    assert list(current(root).parent.iterdir()) == [current(root)]


def test_native_current_file_facade_retains_failed_publication_extent(native_module, detached, tmp_path):
    root, envelope = detached
    outside = tmp_path / "outside"
    outside.mkdir()
    sentinel = outside / "current.json"
    sentinel.write_text("private sentinel")
    current(root).parent.parent.mkdir(parents=True)
    current(root).parent.symlink_to(outside)
    owner = NativeRoleCheckpointOpener(native_module)
    with pytest.raises(RoleCheckpointIOError) as raised:
        owner.publish_current(root, "session-1", envelope)
    assert raised.value.extent is FileExtent.NOT_APPLIED
    assert raised.value.errno in {errno.ENOTDIR, errno.ELOOP}
    assert raised.value.cleanup == 0
    with pytest.raises(AgentSessionCheckpointError, match="unreadable"):
        owner.read_current(root, "session-1")
    assert native_module.RoleCheckpointAuthentication(3).read_current(str(root), "session-1")[0] == FileCode.INVALID_VERSION
    assert sentinel.read_text() == "private sentinel"
