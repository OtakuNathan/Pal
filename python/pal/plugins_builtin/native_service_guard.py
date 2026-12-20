"""Admission and endpoint checks for public resident service facets."""
from contextvars import ContextVar
import errno
import json
import os
from pathlib import Path
import socket
import sqlite3
import stat

from pal.packages.uninstall import removal_record
from pal.plugins_builtin.native_tool_support import NativeToolMountError


# Set only around installation of the attachment in its own interpreter.
# The native roster has already checked enablement under the root lease.
private_attachment: ContextVar[tuple[Path, str] | None] = ContextVar("private_attachment", default=None)


def check_service_root(root: Path, plugin_id: str, *, enabling: bool = False) -> None:
    if "PAL_BUNSHIN_ROLE_ASSIGNMENT_TOKEN" in os.environ or os.path.lexists(root / "role_pack.json"):
        raise NativeToolMountError(f"{plugin_id}: public tools cannot be mounted in a role")
    if private_attachment.get() == (root, plugin_id):
        if not root.is_dir() or root.is_symlink():
            raise NativeToolMountError(f"{plugin_id}: invalid private root")
        return
    if removal_record(root, plugin_id):
        raise NativeToolMountError(f"{plugin_id}: plugin removal pending or complete")
    # Discovery must not initialize or modify the resident settings database.
    db = sqlite3.connect((root / "pal.sqlite3").absolute().as_uri() + "?mode=ro", uri=True)
    try:
        row = db.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key=?", (f"plugin.enabled:{plugin_id}",)).fetchone()
        value = json.loads(row[0]) if row else None
        if row and value is not True and not (enabling and value is False):
            raise NativeToolMountError(f"{plugin_id}: plugin disabled")
    finally:
        db.close()


def reclaim_manager_socket(root: Path, plugin_id: str, path: Path, port: Path) -> None:
    """Recover a refused Unix endpoint under the resident's exclusive root lease."""
    occupied = f"{plugin_id}: endpoint still occupied"
    if os.path.lexists(port):
        raise NativeToolMountError(occupied)
    try:
        before = path.lstat()
    except FileNotFoundError:
        return
    if (os.name != "posix" or path != root / "data" / plugin_id / "manager.sock"
            or not stat.S_ISSOCK(before.st_mode) or before.st_uid != os.geteuid() or before.st_nlink != 1):
        raise NativeToolMountError(occupied)
    for directory in (root, root / "data", path.parent):
        info = directory.lstat()
        if not stat.S_ISDIR(info.st_mode) or info.st_uid != os.geteuid() or (directory == root and info.st_mode & 0o077):
            raise NativeToolMountError(occupied)
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as probe:
        probe.setblocking(False)
        if probe.connect_ex(os.fspath(path)) != errno.ECONNREFUSED:
            raise NativeToolMountError(occupied)
    if not os.path.samestat(before, path.lstat()) or os.path.lexists(port):
        raise NativeToolMountError(occupied)
    path.unlink()
