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


def invoke(driver, operation, root, session=None, raw=None, *, limit=None):
    args = [str(driver), operation, str(root)]
    if session is not None:
        args.append(session)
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
    owner = native_module.RoleCheckpointAuthentication(6)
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



def test_native_current_inventory_and_retirement_keep_unrelated_entries(direct_driver, detached, tmp_path):
    root, envelope = detached
    assert invoke(direct_driver, "inventory", root)["code"] == FileCode.ABSENT
    assert invoke(direct_driver, "retire", root, "session-1")["code"] == FileCode.ABSENT
    assert list(root.iterdir()) == []
    raw = json.dumps(envelope)
    assert invoke(direct_driver, "publish", root, "session-1", raw)["code"] == FileCode.OK
    other = _private_checkpoint()
    other["logical_coroutine_id"] = other["runtime_snapshot"]["logical_coroutine_id"] = "another-session"
    other_raw = json.dumps(seal_agent_session_checkpoint(tmp_path / "origin", other))
    assert invoke(direct_driver, "publish", root, "another-session", other_raw)["code"] == FileCode.OK
    catalog = current(root).parent.parent
    (catalog / "unrelated").write_text("keep me")
    (catalog / "empty-session").mkdir()
    (current(root).parent / "keep").write_text("unrelated file")
    observed = invoke(direct_driver, "inventory", root)
    assert observed["code"] == FileCode.OK and observed["sessions"] == ["another-session", "session-1"]
    assert observed["extent"] == FileExtent.NOT_APPLIED
    retired = invoke(direct_driver, "retire", root, "session-1")
    assert retired["code"] == FileCode.OK and retired["extent"] == FileExtent.COMMITTED
    assert not current(root).exists()
    assert (current(root).parent / "keep").read_text() == "unrelated file"
    again = invoke(direct_driver, "retire", root, "session-1")
    assert again["code"] == FileCode.ABSENT and again["extent"] == FileExtent.NOT_APPLIED
    retired = invoke(direct_driver, "retire", root, "another-session")
    assert retired["code"] == FileCode.OK and retired["extent"] == FileExtent.COMMITTED
    assert not (catalog / "another-session").exists()
    assert invoke(direct_driver, "inventory", root)["sessions"] == []
    assert (catalog / "empty-session").is_dir()
    assert (catalog / "unrelated").read_text() == "keep me"
    assert not (root / "data/security/runtime_state.key").exists()


@pytest.mark.parametrize("kind", ["directory-link", "file-link", "nonregular"])
def test_native_current_inventory_and_retirement_refuse_ambiguous_physical_entries(direct_driver, detached, tmp_path, kind):
    root, envelope = detached
    assert invoke(direct_driver, "publish", root, "session-1", json.dumps(envelope))["code"] == FileCode.OK
    bad = current(root).parent.parent / "bad-session"
    outside = tmp_path / "outside"
    outside.mkdir()
    sentinel = outside / "current.json"
    sentinel.write_text("private sentinel")
    if kind == "directory-link":
        bad.symlink_to(outside)
    else:
        bad.mkdir()
        if kind == "file-link":
            (bad / "current.json").symlink_to(sentinel)
        else:
            (bad / "current.json").mkdir()
    observed = invoke(direct_driver, "inventory", root)
    assert observed["code"] not in {FileCode.OK, FileCode.ABSENT} and observed["sessions"] == []
    refused = invoke(direct_driver, "retire", root, "bad-session")
    assert refused["code"] not in {FileCode.OK, FileCode.ABSENT} and refused["extent"] == FileExtent.NOT_APPLIED
    assert current(root).is_file() and sentinel.read_text() == "private sentinel"
    assert (bad / "current.json").exists()
    assert invoke(direct_driver, "retire", root, "..")["code"] == FileCode.INVALID_PATH


def test_actual_selected_manager_checkpoint_reconciliation_uses_fixed_native_inventory_and_retirement(native_module, monkeypatch):
    from pal.bunshin.checkpoint import LogicalCoroutineCheckpointStore
    from pal.bunshin.repository import BunshinRepository
    from tests.test_bunshin_role_protocol import BunshinRoleProtocolTests

    fixture = BunshinRoleProtocolTests()
    fixture.setUp()
    try:
        repo = BunshinRepository(fixture.runtime_root, checkpoint_opener=NativeRoleCheckpointOpener(native_module))
        store = LogicalCoroutineCheckpointStore(fixture.runtime_root, repo.checkpoint_opener)
        paths = [store.current_path(key) for key in ("session-router", "orphan-session")]
        for target in paths:
            target.parent.mkdir(parents=True)
            # Inventory/terminal retirement does not depend on the ability
            # to decrypt an old or already damaged derived record.
            target.write_text("{}")
        unrelated = paths[1].parent / "keep"
        unrelated.write_text("unrelated")
        old_iter, old_unlink, old_rmdir = Path.iterdir, Path.unlink, Path.rmdir

        def check_path(path):
            if path == store.root or store.root in path.parents:
                pytest.fail("Native selected Manager entered Python current-file custody")

        def iter_path(path, *args, **kwargs):
            check_path(path)
            return old_iter(path, *args, **kwargs)

        def unlink_path(path, *args, **kwargs):
            check_path(path)
            return old_unlink(path, *args, **kwargs)

        def rmdir_path(path, *args, **kwargs):
            check_path(path)
            return old_rmdir(path, *args, **kwargs)

        with monkeypatch.context() as patch:
            patch.setattr(Path, "iterdir", iter_path)
            patch.setattr(Path, "unlink", unlink_path)
            patch.setattr(Path, "rmdir", rmdir_path)
            assert repo.role_maintenance.reconcile_role_session_checkpoints() == ("orphan-session",)
            assert store.list_logical_coroutine_ids() == ("session-router",)
            assert repo.role_maintenance.reconcile_role_session_checkpoints() == ()
            assert paths[0].read_text() == "{}"
            # Simulate an already committed terminal session, not an
            # action owned by the physical file port.
            with repo.database.write_connection() as connection:
                connection.execute("UPDATE bunshin_role_sessions SET status='completed' WHERE session_id='session-router'")
            assert repo.role_maintenance.reconcile_role_session_checkpoints() == ("session-router",)
            assert store.list_logical_coroutine_ids() == ()
        assert not paths[0].exists()
        assert not paths[1].exists() and unrelated.read_text() == "unrelated"
        assert native_module.RoleCheckpointAuthentication(4).inventory_current(str(fixture.runtime_root))[0][0] == FileCode.INVALID_VERSION
    finally:
        from shutil import rmtree
        rmtree(fixture.runtime_root)
