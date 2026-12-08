"""Cold production launch boundary for the independent Native executable.

Never import the transitional extension or a Python business owner here.
The executable belongs to the same installation prefix as the CLI; the
native 'run' command itself is responsible for actual graph admission.
"""
from __future__ import annotations

from importlib.util import find_spec
import os
from pathlib import Path
import sys
import sysconfig


def installed_executable() -> Path:
    return Path(sysconfig.get_path("scripts")) / "pal-native"


def requested_native(requested: bool | None, executable: Path) -> bool:
    if requested is not None:
        return requested
    # A transitional native wheel still expresses native intent. Its
    # extension must not become a fallback for a missing standalone bundle.
    return os.path.lexists(executable) or find_spec("_pal_native_resident") is not None


def launch(executable: Path, root: Path) -> int:
    """Replace this process; never launch the Python business host on error."""
    try:
        os.execv(executable, [str(executable), "run", "--runtime-root", str(root)])
    except OSError as exc:
        print(f"Pal native resident executable is unavailable at {executable}: {exc}. "
              "Use --python-core for explicit rollback.", file=sys.stderr)
        return 2
    raise AssertionError("execv returned without an error")
