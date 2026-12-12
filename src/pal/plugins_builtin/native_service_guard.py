"""Read-only admission checks for public resident service facets."""
import json
import os
from pathlib import Path
import sqlite3

from pal.packages.uninstall import removal_record
from pal.plugins_builtin.native_tool_support import NativeToolMountError


def check_service_root(root: Path, plugin_id: str, *, enabling: bool = False) -> None:
    if "PAL_BUNSHIN_ROLE_ASSIGNMENT_TOKEN" in os.environ or os.path.lexists(root / "role_pack.json"):
        raise NativeToolMountError(f"{plugin_id}: public tools cannot be mounted in a role")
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
