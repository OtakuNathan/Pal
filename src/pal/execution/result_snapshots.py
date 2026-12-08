"""L1-owned output files. Publishing and retiring references are separate from I/O."""
from __future__ import annotations

from contextlib import contextmanager, suppress
from dataclasses import dataclass
from enum import IntEnum
from typing import Any, Callable, ContextManager, Iterable, Mapping, Protocol, TYPE_CHECKING
import hashlib
import logging
import os
from pathlib import Path
import tempfile
import threading
from uuid import uuid4

from pal.execution.file_state import resolve_path_entry
from pal.execution.output_rules import OMISSION_MARKER, PYTHON_OUTPUT_RULES, render_preview
from pal.memory.history_contracts import SnapshotReferenceSource
from pal.shared.result_snapshot import NativeHistoryReplacementFacts, ResultSnapshotRef, turn_snapshot_refs

if TYPE_CHECKING:
    from pal.memory.history_contracts import HistoryReadPort

LOG = logging.getLogger(__name__)


class SnapshotOwnerKind(IntEnum):
    HISTORY = 1
    REQUEST = 2
    NAMED = 3
    LOAN = 4
    RESTORE = 5


@dataclass(frozen=True, slots=True)
class SnapshotOwner:
    kind: SnapshotOwnerKind
    scope: str
    turn: str = ""


SnapshotStream = tuple[str, str | os.PathLike[str], int, int]


class ResultSnapshotStorePort(Protocol):
    root: Path
    def new_owner(self) -> SnapshotOwner: ...
    def capture(self, text: str, *, call_id: str, lifetime: str, coverage: str = "unknown") -> ResultSnapshotRef: ...
    def capture_chunks(self, chunks: Iterable[bytes], *, call_id: str, lifetime: str, coverage: str = "unknown") -> ResultSnapshotRef: ...
    def capture_streams(self, streams: Iterable[SnapshotStream], *, call_id: str, lifetime: str) -> ResultSnapshotRef: ...
    def preview(self, ref: ResultSnapshotRef, budget: int = 1000) -> str: ...
    def validate_reference(self, ref: ResultSnapshotRef) -> None: ...
    def validate_restore_references(self, refs: Iterable[ResultSnapshotRef]) -> None: ...
    def manages_path(self, path: str | os.PathLike[str], *, include_parents: bool = False, follow_final_symlink: bool = True) -> bool: ...
    def lookup_path(self, path: str | os.PathLike[str]) -> ResultSnapshotRef | None: ...
    def references(self) -> tuple[ResultSnapshotRef, ...]: ...
    def own(self, owner: SnapshotOwner | str, refs: Iterable[ResultSnapshotRef]) -> None: ...
    def recover_owner(self, owner: SnapshotOwner, refs: Iterable[ResultSnapshotRef]) -> None: ...
    def extend_owner(self, owner: SnapshotOwner, refs: Iterable[ResultSnapshotRef]) -> None: ...
    def release(self, owner: SnapshotOwner | str) -> None: ...
    def retain_delivery(self, refs: Iterable[ResultSnapshotRef], *, lifetime: str, call_id: str) -> None: ...
    def finish_delivery(self, *, lifetime: str, call_id: str) -> None: ...
    def finish_references(self, refs: Iterable[ResultSnapshotRef]) -> None: ...
    def bind_history(self, history: HistoryReadPort) -> None: ...
    def unbind_history(self, history: HistoryReadPort) -> None: ...
    def pin_history_request(self, history: HistoryReadPort, turn_id: str) -> None: ...
    def lease_request(self, turn_id: str) -> SnapshotOwner: ...
    def finish_turn(self, turn_id: str) -> None: ...
    def pin(self, refs: Iterable[ResultSnapshotRef]) -> ContextManager[None]: ...
    def detach_histories(self) -> None: ...
    def reset_transient(self) -> None: ...
    def discard_pending(self) -> None: ...
    def reap(self) -> None: ...
    def snapshot_state(self) -> Mapping[str, Any]: ...
    def restore_refs(self, payload: Mapping[str, Any]) -> None: ...
    def finish_restore(self) -> None: ...
    def close(self) -> None: ...


SnapshotStoreFactory = Callable[[Path | None], ResultSnapshotStorePort]


class SnapshotFileEffects:
    def __init__(self, runtime_root: Path | None = None):
        self.root = ((Path(runtime_root) / "data" / "result-snapshots") if runtime_root
                     else Path(tempfile.mkdtemp(prefix="pal-result-snapshots-")))

    @staticmethod
    def new_owner() -> SnapshotOwner:
        return SnapshotOwner(SnapshotOwnerKind.NAMED, uuid4().hex)

    def capture(self, text: str, *, call_id: str, lifetime: str, coverage: str = "unknown") -> ResultSnapshotRef:
        return self.capture_chunks((text.encode("utf-8"),), call_id=call_id, lifetime=lifetime, coverage=coverage)

    def capture_chunks(self, chunks: Iterable[bytes], *, call_id: str, lifetime: str, coverage: str = "unknown") -> ResultSnapshotRef:
        self.root.mkdir(parents=True, exist_ok=True, mode=0o700)
        identity = uuid4().hex
        path = self.root / (identity + ".txt")
        temporary = self.root / (identity + ".pending")
        digest, size = hashlib.sha256(), 0
        created = published = False
        try:
            with temporary.open("xb") as output:
                created = True
                os.chmod(temporary, 0o600)
                for chunk in chunks:
                    output.write(chunk)
                    digest.update(chunk)
                    size += len(chunk)
                output.flush()
                os.fsync(output.fileno())
            os.chmod(temporary, 0o400)
            # Never overwrite a file identity or clean up an entry that this
            # particular capture did not create.
            os.link(temporary, path)
            published = True
            temporary.unlink()
        except BaseException:
            if created:
                temporary.unlink(missing_ok=True)
            if published:
                path.unlink(missing_ok=True)
            raise
        ref = ResultSnapshotRef(identity, str(path.resolve()), digest.hexdigest(), size, call_id, coverage)
        # Publication may have committed before receipt conversion failed.
        # Never unlink a possibly owned file on an unknown outcome.
        self._publish_capture(ref, lifetime=lifetime, call_id=call_id)
        return ref

    def capture_streams(self, streams: Iterable[SnapshotStream], *, call_id: str, lifetime: str) -> ResultSnapshotRef:
        """Copy only the observed byte intervals, decoding bounded chunks as UTF-8."""
        import codecs
        def chunks():
            for label, path, start, end in streams:
                if end < start:
                    raise OSError("output snapshot bounds moved backwards")
                yield (label + ":\n").encode()
                decoder = codecs.getincrementaldecoder("utf-8")(errors="replace")
                with Path(path).open("rb") as source:
                    source.seek(start)
                    remaining = end - start
                    while remaining:
                        data = source.read(min(256 * 1024, remaining))
                        if not data:
                            raise OSError("output file is shorter than the captured snapshot")
                        remaining -= len(data)
                        yield decoder.decode(data).encode("utf-8")
                    yield decoder.decode(b"", final=True).encode("utf-8")
                yield b"\n"
        return self.capture_chunks(chunks(), call_id=call_id, lifetime=lifetime,
                                    coverage="captured stdout/stderr byte ranges")

    def preview(self, ref: ResultSnapshotRef, budget: int = 1000) -> str:
        return file_preview(ref, budget)

    def _publish_capture(self, ref: ResultSnapshotRef, *, lifetime: str, call_id: str) -> None:
        raise NotImplementedError("snapshot ownership backend must publish a capture")

    def manages_path(self, path, *, include_parents=False, follow_final_symlink=True) -> bool:
        candidate = Path(path).expanduser().resolve() if follow_final_symlink else resolve_path_entry(path)
        roots = (self.root.resolve(), resolve_path_entry(self.root))
        return any(candidate.is_relative_to(root) or (include_parents and root.is_relative_to(candidate))
                   for root in roots)

    def validate_reference(self, ref: ResultSnapshotRef) -> None:
        self._validate_path(ref)

    def validate_restore_references(self, refs: Iterable[ResultSnapshotRef]) -> None:
        for ref in refs:
            self.validate_reference(ref)

    def close(self) -> None:
        pass

    def _validate_path(self, ref):
        expected = self.root.resolve() / (ref.snapshot_id + ".txt")
        if (len(ref.snapshot_id) != 32 or any(c not in "0123456789abcdef" for c in ref.snapshot_id)
                or Path(ref.path) != expected
                or expected.is_symlink()):
            raise ValueError("invalid result snapshot path")


class ResultSnapshotStore(SnapshotFileEffects):
    def __init__(self, runtime_root: Path | None = None):
        super().__init__(runtime_root)
        self._refs: dict[str, ResultSnapshotRef] = {}
        self._owners: dict[object, set[str]] = {}
        self._pending: dict[tuple[str, str], set[str]] = {}
        self._histories: dict[int, object] = {}
        self._listeners: dict[int, object] = {}
        self._lock = threading.RLock()
        # A missed ownership notification makes future collection unsafe.
        # Keep this store conservative for its lifetime; an incremental
        # notification cannot reconstruct an earlier missed ownership change.
        self._reclamation_disabled = False

    def _publish_capture(self, ref: ResultSnapshotRef, *, lifetime: str, call_id: str) -> None:
        with self._lock:
            self._refs[ref.snapshot_id] = ref
            self._pending.setdefault((lifetime, call_id), set()).add(ref.snapshot_id)

    def lookup_path(self, path) -> ResultSnapshotRef | None:
        resolved = str(Path(path).expanduser().resolve())
        with self._lock:
            return next((r for r in self._refs.values() if r.path == resolved), None)

    def pin_history_request(self, history, turn_id: str) -> None:
        self.bind_history(history)
        with self._lock:
            ids = set().union(*(refs for owner, refs in self._owners.items()
                                if isinstance(owner, tuple) and owner[0] == id(history)))
            self.own(("request", turn_id), (self._refs[i] for i in ids))
            self.reap()

    def lease_request(self, turn_id: str) -> SnapshotOwner:
        """Transfer the request's readable snapshots to an independent consumer."""
        owner = self.new_owner()
        with self._lock:
            ids = self._owners.get(("request", turn_id), ())
            self.own(owner, (self._refs[i] for i in ids))
        return owner

    def finish_turn(self, turn_id: str) -> None:
        self.release(("request", turn_id))

    def references(self) -> tuple[ResultSnapshotRef, ...]:
        with self._lock:
            return tuple(self._refs.values())

    def own(self, owner: object, refs) -> None:
        with self._lock:
            refs = tuple(refs)
            for ref in refs:
                self._validate_path(ref)
                self._refs[ref.snapshot_id] = ref
            if refs:
                self._owners[owner] = {ref.snapshot_id for ref in refs}
            else:
                self._owners.pop(owner, None)

    def recover_owner(self, owner: SnapshotOwner, refs: Iterable[ResultSnapshotRef]) -> None:
        self.own(owner, refs)

    def extend_owner(self, owner: SnapshotOwner, refs: Iterable[ResultSnapshotRef]) -> None:
        with self._lock:
            retained = {key: self._refs[key] for key in self._owners.get(owner, ())}
            retained.update((ref.snapshot_id, ref) for ref in refs)
            self.own(owner, retained.values())

    def release(self, owner: object) -> None:
        with self._lock:
            self._owners.pop(owner, None)
            self.reap()

    def finish_references(self, refs) -> None:
        ids = {ref.snapshot_id for ref in refs}
        with self._lock:
            for key, pending in tuple(self._pending.items()):
                pending.difference_update(ids)
                if not pending:
                    self._pending.pop(key, None)
            self.reap()

    def finish_delivery(self, *, lifetime: str, call_id: str) -> None:
        with self._lock:
            self._pending.pop((lifetime, call_id), None)
            self.reap()

    def retain_delivery(self, refs, *, lifetime: str, call_id: str) -> None:
        """Pin an existing copy while a read hands it to a new L1 result."""
        with self._lock:
            for ref in refs:
                self._validate_path(ref)
                self._refs[ref.snapshot_id] = ref
                self._pending.setdefault((lifetime, call_id), set()).add(ref.snapshot_id)

    def bind_history(self, history) -> None:
        key = id(history)
        with self._lock:
            if key in self._histories:
                return
            def apply_change(old_ids, read_records):
                # Acquire all successor owners before dropping predecessors.
                with self._lock:
                    try:
                        # Stage the entire update: a later validation failure
                        # must not replace even a same-turn predecessor owner.
                        owners = self._owners.copy()
                        references = self._refs.copy()
                        records = read_records()
                        for turn_id, refs in records:
                            for ref in refs:
                                self._validate_path(ref)
                                references[ref.snapshot_id] = ref
                            if refs:
                                owners[(key, turn_id)] = {ref.snapshot_id for ref in refs}
                            else:
                                owners.pop((key, turn_id), None)
                        new_ids = {turn_id for turn_id, _ in records}
                        for turn_id in old_ids:
                            if turn_id not in new_ids:
                                owners.pop((key, turn_id), None)
                    except Exception:
                        self._reclamation_disabled = True
                        # Configured logging handlers are outside the core
                        # ownership boundary and may themselves fail.
                        with suppress(Exception):
                            LOG.exception("History snapshot retention failed; reclamation disabled for this store lifetime")
                        return
                    self._refs, self._owners = references, owners
                    try:
                        self.reap()
                    except Exception:
                        # Ownership is installed. Cleanup is best effort and
                        # must not abort the history/root publication either.
                        with suppress(Exception):
                            LOG.exception("History snapshot cleanup failed after ownership transfer")
            def validate_values(refs):
                for ref in refs:
                    self._validate_path(ref)

            def validate_references(_turn_id, facts):
                validate_values(facts.materialize())

            def changed_references(turn_id, facts):
                apply_change((turn_id,), lambda: ((turn_id, facts.materialize()),))

            def changed(old, new):
                apply_change(tuple(turn.turn_id for turn in old),
                             lambda: tuple((turn.turn_id, turn_snapshot_refs(turn)) for turn in new))

            def validate(turns):
                for turn in turns:
                    validate_values(turn_snapshot_refs(turn))

            def validate_replacement(facts: NativeHistoryReplacementFacts) -> None:
                for _, value in facts.successors:
                    validate_values(value.materialize())

            def changed_replacement(facts: NativeHistoryReplacementFacts) -> None:
                apply_change(facts.retired, lambda: tuple((turn_id, value.materialize())
                                                          for turn_id, value in facts.successors))

            capture = history.capture_snapshot_references if isinstance(history, SnapshotReferenceSource) else None
            initial = capture() if capture is not None else None
            if initial is None:
                validate(history.turns)
                history.add_change_listener(changed, validate=validate,
                                            validate_references=validate_references, changed_references=changed_references)
            else:
                validate_replacement(initial.facts)
                initial.check_current()
                history.add_change_listener(changed, validate=validate, validate_references=validate_references,
                                            changed_references=changed_references, validate_replacement_references=validate_replacement,
                                            changed_replacement_references=changed_replacement)
            self._histories[key] = history
            self._listeners[key] = changed
            if initial is None:
                changed((), history.turns)
            else:
                changed_replacement(initial.facts)

    def unbind_history(self, history) -> None:
        """Release one temporary history without disturbing resident owners."""
        with self._lock:
            key = id(history)
            listener = self._listeners.pop(key, None)
            self._histories.pop(key, None)
            if listener is not None:
                history.remove_change_listener(listener)
            for owner in tuple(self._owners):
                if isinstance(owner, tuple) and owner[0] == key:
                    self._owners.pop(owner)
            self.reap()

    def detach_histories(self):
        """Restore boundary: discard old roots while restored references are pinned."""
        with self._lock:
            for key, history in self._histories.items():
                history.remove_change_listener(self._listeners[key])
                for owner in tuple(self._owners):
                    if isinstance(owner, tuple) and owner[0] == key:
                        self._owners.pop(owner)
            self._histories.clear()
            self._listeners.clear()

    def reset_transient(self):
        with self._lock:
            self._pending.clear()
            for owner in tuple(self._owners):
                if owner == "restoring" or isinstance(owner, tuple) and owner[0] == "request":
                    self._owners.pop(owner)
            self.reap()

    @contextmanager
    def pin(self, refs):
        owner = self.new_owner()
        self.own(owner, refs)
        try:
            yield
        finally:
            self.release(owner)

    def reap(self) -> None:
        with self._lock:
            if self._reclamation_disabled:
                return
            live = set().union(*self._owners.values(), *self._pending.values())
            for identity, ref in tuple(self._refs.items()):
                if identity in live:
                    continue
                try:
                    self._validate_path(ref)
                    Path(ref.path).unlink(missing_ok=True)
                except (OSError, ValueError):
                    LOG.exception("Could not retire result snapshot %s", identity)
                else:
                    self._refs.pop(identity, None)

    def snapshot_state(self):
        with self._lock:
            return {"refs": [ref.to_dict() for ref in self._refs.values()]}

    def discard_pending(self):
        with self._lock:
            self._pending.clear()
            self.reap()

    def finish_restore(self):
        self.release("restoring")
        if self._reclamation_disabled:
            return
        if not self.root.exists():
            return
        for path in self.root.iterdir():
            if (path.suffix not in {".txt", ".pending"} or path.stem in self._refs
                    or len(path.stem) != 32 or any(c not in "0123456789abcdef" for c in path.stem)):
                continue
            try:
                path.unlink()
            except OSError:
                LOG.exception("Could not remove orphan snapshot %s", path.name)

    def restore_refs(self, payload):
        # Do not collect until restored L1 has acquired its references.
        restored = {}
        for item in payload.get("refs", ()):
            ref = ResultSnapshotRef.from_dict(item)
            self._validate_path(ref)
            restored[ref.snapshot_id] = ref
        with self._lock:
            self._refs.update(restored)
            self._pending.clear()
            for owner in tuple(self._owners):
                if isinstance(owner, tuple) and owner[0] == "request":
                    self._owners.pop(owner)
            self._owners["restoring"] = set(restored)


def render_snapshot_hint(ref: ResultSnapshotRef) -> str:
    return f"Output snapshot: {ref.path}\nCoverage: {ref.coverage}."


def snapshot_hint_variants(ref: ResultSnapshotRef) -> tuple[str, str]:
    """Recognize both delivery formats for legacy L1 without rewriting it.

    Longest first so archival removal consumes the whole old hint, not only
    the common path/coverage header.
    """
    short = render_snapshot_hint(ref)
    legacy = (short + "\nImmutable captured output, not current source state. "
              "Locate relevant lines with rg -n; if file size is unknown, inspect it with wc -lc. "
              "Read bounded ranges with read_file. For oversized lines, use run_shell to extract "
              "bounded character/byte fragments from this file rather than copying it again. "
              "Query again if current state is needed; do not replay side-effecting operations merely to refresh output.")
    return legacy, short


def head_tail(text: str, budget: int) -> tuple[str, tuple[tuple[int, int], ...]]:
    layout = PYTHON_OUTPUT_RULES.head_tail(len(text), max(0, budget))
    return render_preview(text, layout), tuple((item.begin, item.end) for item in layout.segments)

def capture_stream_files(store: ResultSnapshotStorePort, streams: Iterable[SnapshotStream], *, call_id: str, lifetime: str) -> ResultSnapshotRef:
    return store.capture_streams(streams, call_id=call_id, lifetime=lifetime)


def file_preview(ref, budget=1000):
    size = max(0, int(budget))
    with Path(ref.path).open("rb") as source:
        head = source.read(size // 2)
        if ref.size_bytes <= size:
            source.seek(0)
            return source.read(size).decode("utf-8", errors="replace")
        source.seek(max(0, ref.size_bytes - size // 2))
        tail = source.read(size // 2)
    return head.decode("utf-8", errors="replace") + OMISSION_MARKER + tail.decode("utf-8", errors="replace")
