"""Portable reader/writer for the native encrypted mmap resident format.

The authenticated head is the sole durable cursor. Ciphertext outside its
committed extent is never replayed, even when it is a complete valid record.
"""
from __future__ import annotations

from dataclasses import dataclass
import hashlib
import hmac
import mmap
import os
from pathlib import Path
import secrets
import stat
import struct
from typing import Any

from cryptography.hazmat.primitives.ciphers.aead import AESGCM
from cryptography.exceptions import InvalidTag

from pal.foundation.encryption import _load_or_create_runtime_master_key, _read_runtime_master_key
from pal.memory.persistence.checkpoint import ResidentCheckpointError
from pal.memory.persistence.contracts import validate_runtime_snapshot
from pal.memory.persistence.journal_fence import HEAD_NAME, entry_exists, journal_fence, generation_exists
from pal.memory.persistence.journal_values import _indexed, _snapshot
from pal.memory.persistence.journal_wire import MAX_RECORD, JournalCode, MappedJournalError, WriteExtent, _pack, _unpack

MAX_EXTENT = 8 * 1024 * 1024 * 1024
_HEAD = struct.Struct(">8s32sQQ32s")
_RECORD = struct.Struct(">8sB7xQQQ32s32s")
HEAD_SIZE = _HEAD.size + 32
TAG_SIZE = 16
ZERO = bytes(32)


@dataclass(frozen=True, slots=True)
class Head:
    generation: bytes
    sequence: int
    extent: int
    tail: bytes

    @property
    def log_name(self) -> str:
        return f"resident_state.v2.{self.generation.hex()}.log"


def _mac(key: bytes, data: bytes) -> bytes:
    return hmac.digest(key, data, "sha256")


def _encode_head(master: bytes, head: Head) -> bytes:
    if not 0 < head.sequence <= 2**64-1 or not _RECORD.size + TAG_SIZE <= head.extent <= MAX_EXTENT:
        raise MappedJournalError(JournalCode.INVALID)
    body = _HEAD.pack(b"PALJNL2H", head.generation, head.sequence, head.extent, head.tail)
    return body + _mac(_mac(master, b"pal-resident-v2/head"), body)


def _decode_head(master: bytes, data: bytes) -> Head:
    if len(data) != HEAD_SIZE:
        raise MappedJournalError(JournalCode.INVALID)
    if not hmac.compare_digest(data[-32:], _mac(_mac(master, b"pal-resident-v2/head"), data[:-32])):
        raise MappedJournalError(JournalCode.AUTHENTICATION)
    magic, generation, sequence, extent, tail = _HEAD.unpack_from(data)
    if magic != b"PALJNL2H" or not sequence or not _RECORD.size + TAG_SIZE <= extent <= MAX_EXTENT:
        raise MappedJournalError(JournalCode.INVALID)
    return Head(generation, sequence, extent, tail)


def _open(directory: int, name: str, flags: int) -> int:
    return os.open(name, flags | os.O_CLOEXEC | os.O_NOFOLLOW | os.O_NONBLOCK, 0o600, dir_fd=directory)


def _read_head(directory: int | None, master: bytes) -> Head | None:
    if directory is None:
        return None
    try:
        fd = _open(directory, HEAD_NAME, os.O_RDONLY)
    except FileNotFoundError:
        return None
    try:
        info = os.fstat(fd)
        if not stat.S_ISREG(info.st_mode) or info.st_size != HEAD_SIZE:
            raise MappedJournalError(JournalCode.INVALID)
        data = bytearray()
        while len(data) < HEAD_SIZE:
            block = os.read(fd, HEAD_SIZE - len(data))
            if not block:
                raise MappedJournalError(JournalCode.INVALID)
            data.extend(block)
        return _decode_head(master, bytes(data))
    finally:
        os.close(fd)


def _fingerprint(fd: int, minimum: int) -> tuple[int, ...]:
    info = os.fstat(fd)
    if not stat.S_ISREG(info.st_mode) or info.st_size < minimum:
        raise MappedJournalError(JournalCode.INVALID)
    return info.st_dev, info.st_ino, info.st_size, info.st_mtime_ns, info.st_ctime_ns




def _identity_fields(value: dict, *, indexed: bool) -> None:
    names = {"schema_version", "logical_coroutine_id", "workflow_id", "stage_key",
             "producer_fencing_token", "runtime_spec_hash", "modules"}
    if not indexed:
        names.add("sequence")
    if (not isinstance(value, dict) or value.keys() != names or value["schema_version"] != "1"
            or value["logical_coroutine_id"] != "pal:resident"
            or any(type(value[k]) is not str or not value[k].strip() for k in
                   ("workflow_id", "stage_key", "runtime_spec_hash"))
            or type(value["producer_fencing_token"]) is not int or value["producer_fencing_token"] <= 0
            or not isinstance(value["modules"], dict)
            or (not indexed and (type(value["sequence"]) is not int or value["sequence"] < 0))):
        raise MappedJournalError(JournalCode.INVALID)


def _ordered(order: Any, records: Any, field: str) -> list:
    if (not isinstance(order, list) or not isinstance(records, dict)
            or any(type(key) is not str or not key.strip() for key in order)
            or len(order) != len(set(order)) or set(order) != set(records)
            or any(not isinstance(records[key], dict) or records[key].get(field) != key for key in order)):
        raise MappedJournalError(JournalCode.INVALID)
    return [records[key] for key in order]


def _identity(value: dict, sequence: int) -> dict:
    _identity_fields(value, indexed=True)
    memory = value["modules"].get("memory")
    if memory is not None:
        if not isinstance(memory, dict) or not isinstance(memory.get("payload"), dict):
            raise MappedJournalError(JournalCode.INVALID)
        payload = memory["payload"]
        if "l1_turns" in payload:
            raise MappedJournalError(JournalCode.INVALID)
        turns = _ordered(payload.get("turn_order"), payload.get("turn_records"), "turn_id")
        for turn in turns:
            if "messages" in turn:
                raise MappedJournalError(JournalCode.INVALID)
            _ordered(turn.get("message_order"), turn.get("message_records"), "message_id")
    if not sequence:
        raise MappedJournalError(JournalCode.INVALID)
    return _snapshot(value, sequence)


def _index(value: dict) -> dict:
    normalized = _unpack(_pack(value))
    _identity_fields(normalized, indexed=False)
    memory = normalized["modules"].get("memory")
    if memory is not None:
        if not isinstance(memory, dict) or not isinstance(memory.get("payload"), dict):
            raise MappedJournalError(JournalCode.INVALID)
        payload = memory["payload"]
        if "turn_order" in payload or "turn_records" in payload:
            raise MappedJournalError(JournalCode.INVALID)
        turns = payload.get("l1_turns")
        if not isinstance(turns, list):
            raise MappedJournalError(JournalCode.INVALID)
        for turn in turns:
            if (not isinstance(turn, dict) or type(turn.get("turn_id")) is not str or
                    "message_order" in turn or "message_records" in turn or not isinstance(turn.get("messages"), list)):
                raise MappedJournalError(JournalCode.INVALID)
            if any(not isinstance(m, dict) or type(m.get("message_id")) is not str for m in turn["messages"]):
                raise MappedJournalError(JournalCode.INVALID)
    indexed = _indexed(normalized)
    _identity(indexed, 1)
    return indexed


def _equal(old: Any, new: Any) -> bool:
    if isinstance(old, bool) != isinstance(new, bool):
        return False
    if isinstance(old, dict) and isinstance(new, dict):
        return old.keys() == new.keys() and all(_equal(v, new[k]) for k, v in old.items())
    if isinstance(old, list) and isinstance(new, list):
        return len(old) == len(new) and all(_equal(a, b) for a, b in zip(old, new))
    return old == new


def _delta(old: Any, new: Any, path: tuple[str, ...] = ()) -> list:
    if isinstance(old, dict) and isinstance(new, dict):
        result = [[1, [*path, key]] for key in sorted(old.keys() - new.keys())]
        for key in sorted(new):
            if key in old:
                result.extend(_delta(old[key], new[key], (*path, key)))
            else:
                result.append([0, [*path, key], new[key]])
        return result
    if _equal(old, new):
        return []
    if isinstance(old, list) and isinstance(new, list) and len(old) < len(new) and _equal(old, new[:len(old)]):
        return [[2, list(path), new[len(old):]]]
    return [[0, list(path), new]]


def _apply(value: dict, operations: Any) -> None:
    if not isinstance(operations, list):
        raise MappedJournalError(JournalCode.INVALID)
    for operation in operations:
        if (not isinstance(operation, list) or len(operation) < 2 or type(operation[0]) is not int
                or operation[0] not in (0, 1, 2) or len(operation) != (2 if operation[0] == 1 else 3)
                or not isinstance(operation[1], list) or not 1 <= len(operation[1]) <= 128
                or any(not isinstance(key, str) for key in operation[1])):
            raise MappedJournalError(JournalCode.INVALID)
        kind, path = operation[:2]
        parent = value
        for key in path[:-1]:
            if not isinstance(parent, dict) or key not in parent:
                raise MappedJournalError(JournalCode.INVALID)
            parent = parent[key]
        if not isinstance(parent, dict):
            raise MappedJournalError(JournalCode.INVALID)
        key = path[-1]
        if kind == 0:
            parent[key] = operation[2]
        elif kind == 1:
            if key not in parent:
                raise MappedJournalError(JournalCode.INVALID)
            del parent[key]
        else:
            if not isinstance(parent.get(key), list) or not isinstance(operation[2], list):
                raise MappedJournalError(JournalCode.INVALID)
            parent[key].extend(operation[2])


def _seal(master: bytes, generation: bytes, kind: int, sequence: int, previous: int,
          prior: bytes, payload: bytes) -> tuple[bytes, bytes]:
    salt = secrets.token_bytes(32)
    header = _RECORD.pack(b"PALJNL2R", kind, sequence, previous, len(payload), salt, prior)
    key = _mac(master, b"pal-resident-v2/record" + generation + salt)
    data = header + AESGCM(key).encrypt(salt[:12], payload, generation + header)
    return data, hashlib.sha256(data).digest()


def _replay(directory: int, master: bytes, head: Head) -> tuple[dict, tuple[int, ...]]:
    fd = _open(directory, head.log_name, os.O_RDONLY)
    try:
        stamp = _fingerprint(fd, head.extent)
        with mmap.mmap(fd, head.extent, access=mmap.ACCESS_READ) as encrypted:
            offset, sequence, prior, state = 0, 0, ZERO, None
            while offset < head.extent:
                if head.extent - offset < _RECORD.size + TAG_SIZE:
                    raise MappedJournalError(JournalCode.INVALID)
                header = encrypted[offset:offset+_RECORD.size]
                magic, kind, current, previous, size, salt, linked = _RECORD.unpack(header)
                end = offset + _RECORD.size + size + TAG_SIZE
                if (magic != b"PALJNL2R" or kind not in (1, 2) or header[9:16] != bytes(7)
                        or not 0 < size <= MAX_RECORD or end > head.extent or not 0 < current <= head.sequence
                        or not hmac.compare_digest(linked, prior)):
                    raise MappedJournalError(JournalCode.INVALID)
                key = _mac(master, b"pal-resident-v2/record" + head.generation + salt)
                try:
                    payload = AESGCM(key).decrypt(salt[:12], encrypted[offset+_RECORD.size:end],
                                                  head.generation + header)
                except InvalidTag as exc:
                    raise MappedJournalError(JournalCode.AUTHENTICATION) from exc
                value = _unpack(payload)
                if state is None:
                    if kind != 1 or previous != 0 or not isinstance(value, dict):
                        raise MappedJournalError(JournalCode.INVALID)
                    state = value
                else:
                    if kind != 2 or previous != sequence or current != sequence + 1:
                        raise MappedJournalError(JournalCode.INVALID)
                    spec_hash = state.get("runtime_spec_hash")
                    _apply(state, value)
                    if state.get("runtime_spec_hash") != spec_hash:
                        raise MappedJournalError(JournalCode.INVALID)
                prior = hashlib.sha256(encrypted[offset:end]).digest()
                sequence, offset = current, end
            if state is None or sequence != head.sequence or not hmac.compare_digest(prior, head.tail):
                raise MappedJournalError(JournalCode.AUTHENTICATION)
            _identity(state, sequence)
            return state, stamp
    except (KeyError, TypeError, ValueError) as exc:
        if isinstance(exc, ResidentCheckpointError):
            raise
        raise MappedJournalError(JournalCode.INVALID) from exc
    finally:
        os.close(fd)


def _write_all(fd: int, data: bytes, offset: int) -> None:
    remaining = memoryview(data)
    while remaining:
        wrote = os.pwrite(fd, remaining, offset)
        if wrote <= 0:
            raise OSError("resident journal write made no progress")
        offset += wrote
        remaining = remaining[wrote:]


def _publish(directory: int, master: bytes, old: Head | None, state: Any, sequence: int,
             rebase: bool) -> tuple[Head, tuple[int, ...], int]:
    generation = secrets.token_bytes(32) if rebase else old.generation
    offset = 0 if rebase else old.extent
    data, digest = _seal(master, generation, 1 if rebase else 2, sequence, 0 if rebase else sequence-1,
                         ZERO if rebase else old.tail, _pack(state))
    head = Head(generation, sequence, offset + len(data), digest)
    encoded = _encode_head(master, head)
    created_log = created_temp = renamed = False
    temporary = f".resident_state.v2.head.{secrets.token_hex(32)}.tmp"
    try:
        fd = _open(directory, head.log_name, os.O_WRONLY | (os.O_CREAT | os.O_EXCL if rebase else 0))
        created_log = rebase
        try:
            stamp = _fingerprint(fd, offset)
            if stamp[2] != offset:
                os.ftruncate(fd, offset)
            _write_all(fd, data, offset)
            os.fsync(fd)
            stamp = _fingerprint(fd, head.extent)
        finally:
            os.close(fd)
        if rebase:
            os.fsync(directory)
        fd = _open(directory, temporary, os.O_WRONLY | os.O_CREAT | os.O_EXCL)
        created_temp = True
        try:
            _write_all(fd, encoded, 0)
            os.fsync(fd)
        finally:
            os.close(fd)
        os.replace(temporary, HEAD_NAME, src_dir_fd=directory, dst_dir_fd=directory)
        renamed = True
        os.fsync(directory)
        return head, stamp, len(data) + HEAD_SIZE
    except BaseException as exc:
        cleanup = 0
        for name, owned in ((temporary, created_temp and not renamed),
                            (head.log_name, created_log and not renamed)):
            if owned:
                try:
                    os.unlink(name, dir_fd=directory)
                except OSError as error:
                    cleanup = error.errno or 0
        if not isinstance(exc, Exception):
            raise
        if isinstance(exc, MappedJournalError) and not renamed:
            raise
        raise MappedJournalError(JournalCode.UNCERTAIN if renamed else JournalCode.IO,
                                 extent=WriteExtent.UNKNOWN if renamed else WriteExtent.NOT_APPLIED,
                                 system=(exc.errno or 0) if isinstance(exc, OSError) else 0, cleanup=cleanup) from exc


class MappedJournalStore:
    """Portable backend. The native backend shares its disk format, not state."""
    def __init__(self, root: Path, *, read_only: bool = False):
        self.root = root.resolve()
        self.read_only = read_only
        self._head: Head | None = None
        self._stamp: tuple[int, ...] | None = None
        self.state: dict | None = None
        self.sequence = self.last_bytes = 0
        self._uncertain = False
        self._fault: Exception | None = None

    @property
    def runtime_spec_hash(self) -> str:
        return self.state["runtime_spec_hash"] if self.state is not None else ""

    @property
    def path(self) -> Path:
        return self.root / "data/core" / (self._head.log_name if self._head else HEAD_NAME)

    def _master(self, *, create: bool = False) -> bytes:
        if create:
            return _load_or_create_runtime_master_key(self.root)
        return _read_runtime_master_key(self.root / "data/security/runtime_state.key")

    def _install(self, head: Head, stamp: tuple[int, ...], state: dict, last_bytes: int = 0) -> None:
        self._head, self._stamp, self.state = head, stamp, state
        self.sequence, self.last_bytes = head.sequence, last_bytes
        self._uncertain = False
        self._fault = None

    def _read_locked(self, directory: int | None) -> dict | None:
        if not entry_exists(directory, HEAD_NAME):
            if self._head is not None:
                raise MappedJournalError(JournalCode.AUTHENTICATION)
            if generation_exists(directory):
                raise MappedJournalError(JournalCode.INVALID)
            if entry_exists(directory, "resident_checkpoint.json") or entry_exists(directory, "resident_journal.jsonl"):
                raise MappedJournalError(JournalCode.LEGACY_PRESENT)
            self._head, self._stamp, self.state = None, None, None
            self.sequence = self.last_bytes = 0
            self._uncertain = False
            self._fault = None
            return None
        master = self._master()
        head = _read_head(directory, master)
        state, stamp = _replay(directory, master, head)
        restored = _identity(state, head.sequence)
        self._install(head, stamp, state)
        return restored

    def read(self) -> dict | None:
        with journal_fence(self.root, write=False) as directory:
            try:
                return self._read_locked(directory)
            except (ResidentCheckpointError, OSError) as exc:
                self._fault = exc
                raise

    def save(self, snapshot: dict, *, rebase: bool = False) -> bool:
        if self.read_only:
            raise MappedJournalError(JournalCode.UNAVAILABLE)
        if self._fault is not None:
            raise self._fault
        candidate = _index(snapshot)
        with journal_fence(self.root, write=True) as directory:
            if self._uncertain:
                self._read_locked(directory)
                rebase = True
            master = self._master(create=not entry_exists(directory, HEAD_NAME) and not generation_exists(directory))
            actual = _read_head(directory, master)
            if actual != self._head:
                raise MappedJournalError(JournalCode.STALE)
            if actual is None:
                if generation_exists(directory):
                    raise MappedJournalError(JournalCode.INVALID)
                if entry_exists(directory, "resident_checkpoint.json") or entry_exists(directory, "resident_journal.jsonl"):
                    raise MappedJournalError(JournalCode.LEGACY_PRESENT)
            else:
                fd = _open(directory, actual.log_name, os.O_RDONLY)
                try:
                    stamp = _fingerprint(fd, actual.extent)
                finally:
                    os.close(fd)
                if rebase or stamp != self._stamp:
                    try:
                        restored, self._stamp = _replay(directory, master, actual)
                    except (ResidentCheckpointError, OSError) as exc:
                        self._fault = exc
                        raise
                    if not _equal(restored, self.state):
                        raise MappedJournalError(JournalCode.AUTHENTICATION)
                if not rebase and candidate["runtime_spec_hash"] != self.runtime_spec_hash:
                    raise MappedJournalError(JournalCode.INVALID)
            base = rebase or actual is None
            payload = candidate if base else _delta(self.state, candidate)
            if not base and not payload:
                self.last_bytes = 0
                return False
            self._commit(directory, master, candidate, payload, self.sequence + 1, base, actual)
            return True

    def _commit(self, directory: int, master: bytes, candidate: dict, payload: Any, sequence: int,
                base: bool, old: Head | None) -> None:
        try:
            head, stamp, written = _publish(directory, master, old, payload, sequence, base)
        except BaseException as exc:
            self._uncertain = not isinstance(exc, MappedJournalError) or exc.extent is WriteExtent.UNKNOWN
            raise
        self._install(head, stamp, candidate, written)
        if base and old is not None:
            try:
                os.unlink(old.log_name, dir_fd=directory)
                os.fsync(directory)
            except FileNotFoundError:
                pass
            except OSError as exc:
                raise MappedJournalError(JournalCode.CLEANUP, extent=WriteExtent.COMMITTED,
                                         system=exc.errno or 0) from exc

    def close(self) -> None:
        pass

    def reset(self, snapshot: dict) -> bool:
        if self.read_only:
            raise MappedJournalError(JournalCode.UNAVAILABLE)
        candidate = _index(snapshot)
        with journal_fence(self.root, write=True) as directory:
            master = self._master(create=not entry_exists(directory, HEAD_NAME) and not generation_exists(directory))
            try:
                head = _read_head(directory, master)
            except MappedJournalError as error:
                if error.code not in (JournalCode.INVALID, JournalCode.AUTHENTICATION):
                    raise
                head = None
            if not entry_exists(directory, HEAD_NAME) and not generation_exists(directory) and (
                entry_exists(directory, "resident_checkpoint.json") or entry_exists(directory, "resident_journal.jsonl")
            ):
                raise MappedJournalError(JournalCode.LEGACY_PRESENT)
            sequence = max(self.sequence, head.sequence if head else 0) + 1
            self._commit(directory, master, candidate, candidate, sequence, True, None)
            return True

    def import_locked(self, directory: int, snapshot: dict) -> None:
        if entry_exists(directory, HEAD_NAME):
            raise MappedJournalError(JournalCode.STALE)
        candidate = _index(snapshot)
        sequence = int(snapshot["sequence"])
        self._commit(directory, self._master(), candidate, candidate, sequence, True, None)
