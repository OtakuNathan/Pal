"""Pin a local, possibly uncommitted source tree for mixed oracle runs."""
from __future__ import annotations

import hashlib
import os
from pathlib import Path
import stat
import subprocess
import sys


def source_digest(root: Path) -> str:
    digest = hashlib.sha256()
    entries = subprocess.check_output([
        "git", "-C", root, "ls-files", "-z", "--cached", "--others", "--exclude-standard",
        "--", "src", "python", "tests/legacy_host", "tests/legacy_runtime_app.py",
        "tests/isolated_demo/developer/private_resident_entry.py",
    ])
    for name in sorted(set(entries.rstrip(b"\0").split(b"\0"))):
        path = root / os.fsdecode(name)
        digest.update(name + b"\0")
        try:
            mode = path.lstat().st_mode
        except FileNotFoundError:
            digest.update(b"deleted\0")
            continue
        digest.update(str(mode).encode("ascii") + b"\0")
        if stat.S_ISLNK(mode):
            digest.update(hashlib.sha256(os.fsencode(os.readlink(path))).digest())
        elif stat.S_ISREG(mode):
            with path.open("rb") as stream:
                digest.update(hashlib.file_digest(stream, "sha256").digest())
        else:
            raise ValueError(f"Unexpected oracle source {name!r}")
    return digest.hexdigest()


if __name__ == "__main__":
    print(source_digest(Path(sys.argv[1] if len(sys.argv) > 1 else ".").resolve()))
