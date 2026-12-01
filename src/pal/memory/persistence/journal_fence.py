"""One directory-inode writer fence for legacy and mapped resident state."""
from __future__ import annotations

from contextlib import contextmanager
import fcntl
import os
from pathlib import Path
from typing import Iterator

HEAD_NAME = "resident_state.v2.head"
_DIRECTORY = os.O_RDONLY | os.O_DIRECTORY | os.O_CLOEXEC | os.O_NOFOLLOW


@contextmanager
def journal_fence(root: Path, *, write: bool) -> Iterator[int | None]:
    root = root.resolve()
    if write:
        root.mkdir(parents=True, exist_ok=True, mode=0o700)
    try:
        parent = os.open(root, _DIRECTORY)
    except FileNotFoundError:
        if write:
            raise
        yield None
        return
    descriptors = [parent]
    try:
        for name in ("data", "core"):
            try:
                child = os.open(name, _DIRECTORY, dir_fd=parent)
            except FileNotFoundError:
                if not write:
                    yield None
                    return
                try:
                    os.mkdir(name, 0o700, dir_fd=parent)
                except FileExistsError:
                    pass
                os.fsync(parent)
                child = os.open(name, _DIRECTORY, dir_fd=parent)
            descriptors.append(child)
            parent = child
        fcntl.flock(parent, fcntl.LOCK_EX if write else fcntl.LOCK_SH)
        yield parent
    finally:
        for descriptor in reversed(descriptors):
            os.close(descriptor)


def entry_exists(directory: int | None, name: str) -> bool:
    if directory is None:
        return False
    try:
        os.stat(name, dir_fd=directory, follow_symlinks=False)
    except FileNotFoundError:
        return False
    return True


def generation_exists(directory: int | None) -> bool:
    if directory is None:
        return False
    prefix, suffix = "resident_state.v2.", ".log"
    scan_fd = os.open(".", _DIRECTORY, dir_fd=directory)
    try:
        with os.scandir(scan_fd) as entries:
            return any(entry.name.startswith(prefix) and entry.name.endswith(suffix)
                       and len(entry.name) == len(prefix) + 64 + len(suffix)
                       and all(c in "0123456789abcdef" for c in entry.name[len(prefix):-len(suffix)])
                       for entry in entries)
    finally:
        os.close(scan_fd)


def mapped_present(directory: int | None) -> bool:
    return entry_exists(directory, HEAD_NAME) or generation_exists(directory)
