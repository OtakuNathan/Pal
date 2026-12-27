"""Capture stable read-only archive inputs for a scheduled workflow."""
from __future__ import annotations

import os
from pathlib import Path
import re
import tempfile


def capture_conversation_archive(runtime_root: Path, workflow_id: str) -> str:
    if os.environ.get("PAL_PLUGIN_STATE") == str(runtime_root):
        source = Path(os.environ.get("PAL_SCHEDULED_ARCHIVE", ""))
        if not source.is_absolute() or source.resolve(strict=True) != source or not source.is_dir():
            raise PermissionError("Scheduled archive capture needs a read grant")
    else:
        source = runtime_root / "data" / "conversation-history"
    target = runtime_root / "data" / "bunshin" / "scheduled-inputs" / workflow_id / "conversation-history"
    if target.is_dir():
        return str(target)
    target.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".archive-", dir=target.parent) as staging:
        snapshot = Path(staging) / "conversation-history"
        snapshot.mkdir()
        for path in sorted(source.glob("*.jsonl")):
            if path.is_symlink() or not path.is_file():
                continue
            # Capture only the observed high-water mark. An incomplete trailing
            # record can be added by the Memory owner in a later occurrence.
            with path.open("rb") as stream:
                data = stream.read(os.fstat(stream.fileno()).st_size)
            end = data.rfind(b"\n")
            with (snapshot / path.name).open("wb") as stream:
                stream.write(data[:end + 1])
                stream.flush()
                os.fsync(stream.fileno())
        os.replace(snapshot, target)
    return str(target)


def archive_identity(value: str) -> str:
    """Retain the original occurrence across retries and owner moves."""
    path = Path(value)
    if path.is_absolute() and path.parts[-5:-2] == ("data", "bunshin", "scheduled-inputs") and path.name == "conversation-history":
        value = path.parent.name
    if not re.fullmatch(r"wf_proactive_[a-f0-9]{64}", value):
        raise ValueError("invalid scheduled archive identity")
    return value


def resolve_archive(runtime_root: Path, value: str) -> Path:
    owner = Path(runtime_root).resolve()
    path = owner / "data/bunshin/scheduled-inputs" / archive_identity(value) / "conversation-history"
    if path.resolve(strict=True) != path or not path.is_dir():
        raise ValueError("invalid scheduled archive snapshot")
    return path
