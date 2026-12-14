"""Encrypted incremental runtime state over the existing resident checkpoint.

The disk cursor advances only after fsync. A new base is published before the
journal is retired, so either side of a process loss remains replayable.
"""
from __future__ import annotations

import json
import os
from pathlib import Path
from typing import TYPE_CHECKING

from pal.memory.persistence.checkpoint import ResidentCheckpointError, ResidentCheckpointStore, _fsync_directory
from pal.memory.persistence.contracts import validate_runtime_snapshot
from pal.foundation.encryption import EncryptedJsonEnvelopeCodec
from pal.memory.persistence.journal_values import _indexed, _snapshot, _changes, _apply
from pal.memory.persistence.journal_fence import HEAD_NAME, entry_exists, journal_fence, mapped_present

if TYPE_CHECKING:
    from pal.memory.persistence.mapped_journal import MappedJournalStore

JOURNAL_VERSION = 1
JOURNAL_KEY_PURPOSE = "pal_resident_journal_v1"




class LegacyResidentJournalStore:
    def __init__(self, runtime_root: Path, *, read_only: bool = False):
        self.root = runtime_root
        self.read_only = read_only
        self.base = ResidentCheckpointStore(runtime_root, read_only=read_only)
        self.path = runtime_root / "data" / "core" / "resident_journal.jsonl"
        self.codec = EncryptedJsonEnvelopeCodec(runtime_root, JOURNAL_KEY_PURPOSE, read_only=read_only)
        self.sequence = 0
        self.state: dict | None = None
        self.tail_offset: int | None = None
        self.last_bytes = 0
        self._uncertain = False

    @property
    def runtime_spec_hash(self) -> str:
        return self.state["runtime_spec_hash"] if self.state is not None else ""

    def read(self) -> dict | None:
        with journal_fence(self.root, write=False) as directory:
            if mapped_present(directory):
                raise ResidentCheckpointError("mapped resident journal is authoritative; reopen the store")
            return self._read_locked()

    def _read_locked(self) -> dict | None:
        snapshot = self.base._read_locked()
        if snapshot is None:
            if self.path.exists() and self.path.stat().st_size:
                raise ResidentCheckpointError("resident journal has no base checkpoint")
            self.state, self.sequence, self.tail_offset = None, 0, None
            return None
        state = _indexed(snapshot)
        sequence = int(snapshot["sequence"])
        offset = 0
        self.tail_offset = None
        if self.path.exists():
            with self.path.open("rb") as stream:
                for line in stream:
                    if not line.endswith(b"\n"):
                        self.tail_offset = offset
                        break
                    offset += len(line)
                    try:
                        envelope = json.loads(line)
                        if (set(envelope) != {"schema_version", "ciphertext"}
                                or type(envelope["schema_version"]) is not int
                                or envelope["schema_version"] != JOURNAL_VERSION
                                or not isinstance(envelope["ciphertext"], str)):
                            raise ValueError("unsupported journal envelope")
                        record = self.codec.decrypt(envelope["ciphertext"])
                        if set(record) != {"sequence", "previous_sequence", "runtime_spec_hash", "operations"}:
                            raise ValueError("invalid journal record")
                        next_sequence = record["sequence"]
                        if type(next_sequence) is not int or type(record["previous_sequence"]) is not int:
                            raise ValueError("invalid journal sequence")
                        if next_sequence < 1 or record["previous_sequence"] != next_sequence - 1:
                            raise ValueError("invalid journal predecessor")
                        if next_sequence <= int(snapshot["sequence"]):
                            continue  # A published base already covers this old journal.
                        if record["previous_sequence"] != sequence or next_sequence != sequence + 1:
                            raise ValueError("resident journal sequence gap")
                        if record["runtime_spec_hash"] != snapshot["runtime_spec_hash"]:
                            raise ValueError("resident journal runtime spec mismatch")
                        if not isinstance(record["operations"], list):
                            raise ValueError("invalid journal operations")
                        _apply(state, record["operations"])
                        sequence = next_sequence
                    except (KeyError, TypeError, ValueError, UnicodeError) as exc:
                        raise ResidentCheckpointError("resident journal contains an invalid complete record") from exc
        restored = _snapshot(state, sequence)
        self.state, self.sequence = state, sequence
        return restored

    def save(self, snapshot: dict, *, rebase: bool = False) -> bool:
        if self.read_only:
            raise ResidentCheckpointError("resident journal is read-only")
        with journal_fence(self.root, write=True) as directory:
            if mapped_present(directory):
                raise ResidentCheckpointError("mapped resident journal is authoritative; legacy write refused")
            return self._save_locked(snapshot, rebase=rebase)

    def _save_locked(self, snapshot: dict, *, rebase: bool) -> bool:
        if self._uncertain:
            # replace/fsync can fail after new bytes became visible. Re-read
            # the actual disk cursor and publish a fresh synchronized base;
            # otherwise a retry could reuse a covered sequence and lose R.
            self._read_locked()
            rebase = True
        try:
            saved = self._save(snapshot, rebase=rebase)
            self._uncertain = False
            return saved
        except BaseException:
            self._uncertain = True
            raise

    def _save(self, snapshot: dict, *, rebase: bool) -> bool:
        snapshot = validate_runtime_snapshot(snapshot)
        state = _indexed(snapshot)
        operations = _changes(self.state, state) if self.state is not None else []
        if not rebase and self.state is not None and not operations:
            self.last_bytes = 0
            return False
        sequence = self.sequence + 1
        snapshot = {**snapshot, "sequence": sequence}
        if rebase or self.state is None:
            self.base._publish_locked(snapshot)
            # Publish updates our cursor even if retiring the superseded log
            # fails. Its covered records remain valid on the next restore.
            self.state, self.sequence = state, sequence
            self.last_bytes = self.base.path.stat().st_size
            self._retire_journal()
            return True
        record = {
            "sequence": sequence, "previous_sequence": self.sequence,
            "runtime_spec_hash": snapshot["runtime_spec_hash"], "operations": operations,
        }
        line = (json.dumps({"schema_version": JOURNAL_VERSION, "ciphertext": self.codec.encrypt(record)},
                           separators=(",", ":")) + "\n").encode("utf-8")
        self.path.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
        created = not self.path.exists()
        descriptor = os.open(self.path, os.O_WRONLY | os.O_CREAT, 0o600)
        previous_size = os.fstat(descriptor).st_size
        try:
            if self.tail_offset is not None:
                os.ftruncate(descriptor, self.tail_offset)
                previous_size = self.tail_offset
            os.lseek(descriptor, 0, os.SEEK_END)
            remaining = memoryview(line)
            while remaining:
                count = os.write(descriptor, remaining)
                if count <= 0:
                    raise OSError("resident journal write made no progress")
                remaining = remaining[count:]
            os.fsync(descriptor)
            if created:
                _fsync_directory(self.path.parent)
        except BaseException:
            # A retry must not append after a failed write. Keep the last
            # acknowledged cursor even when fsync itself fails.
            os.ftruncate(descriptor, previous_size)
            raise
        finally:
            os.close(descriptor)
        self.tail_offset = None
        self.state, self.sequence = state, sequence
        self.last_bytes = len(line)
        return True

    def close(self) -> None:
        pass

    def reset(self, snapshot: dict) -> bool:
        return self.save(snapshot, rebase=True)

    def _retire_journal(self) -> None:
        self.path.unlink(missing_ok=True)
        _fsync_directory(self.path.parent)
        self.tail_offset = None


def open_resident_journal(runtime_root: Path, *, read_only: bool = False) -> LegacyResidentJournalStore | MappedJournalStore:
    """Negotiate the authoritative format; native mode is explicitly selected."""
    with journal_fence(runtime_root, write=False) as directory:
        mapped = mapped_present(directory)
    if mapped:
        from pal.memory.persistence.mapped_journal import MappedJournalStore
        return MappedJournalStore(runtime_root, read_only=read_only)
    return LegacyResidentJournalStore(runtime_root, read_only=read_only)


# Existing public callers continue to open the authoritative resident store.
ResidentJournalStore = open_resident_journal
