"""Explicit references to immutable tool-output copies, never file-read authority."""
from __future__ import annotations

from dataclasses import asdict, dataclass, field
from collections.abc import Callable, Iterator
from typing import Mapping


@dataclass(frozen=True)
class ResultSnapshotRef:
    snapshot_id: str
    path: str
    digest: str
    size_bytes: int
    origin_call_id: str = ""
    coverage: str = "unknown"

    def to_dict(self) -> dict:
        return asdict(self)

    @classmethod
    def from_dict(cls, value: Mapping) -> ResultSnapshotRef:
        return cls(snapshot_id=str(value["snapshot_id"]), path=str(value["path"]),
                   digest=str(value["digest"]), size_bytes=int(value["size_bytes"]),
                   origin_call_id=str(value.get("origin_call_id", "")),
                   coverage=str(value.get("coverage", "unknown")))


@dataclass(frozen=True, slots=True, eq=False)
class NativeHistoryReferenceFacts:
    """Detached native references; explicit portable readers may materialize."""

    pin: object = field(repr=False)
    canonical: bool
    count: int
    _read: Callable[[object], tuple[ResultSnapshotRef, ...]] = field(repr=False)
    _refs: tuple[ResultSnapshotRef, ...] | None = field(default=None, init=False, repr=False)

    def materialize(self) -> tuple[ResultSnapshotRef, ...]:
        if self._refs is None:
            refs = self._read(self.pin)
            if self.canonical and len(refs) != self.count:
                raise RuntimeError("native history reference count changed")
            object.__setattr__(self, "_refs", refs)
            return refs
        return self._refs

    def __len__(self) -> int:
        return self.count

    def __iter__(self) -> Iterator[ResultSnapshotRef]:
        return iter(self.materialize())


@dataclass(frozen=True, slots=True)
class NativeHistoryReplacementFacts:
    """Exact changed/retired owners; unaffected R references remain in place."""

    successors: tuple[tuple[str, NativeHistoryReferenceFacts], ...]
    retired: tuple[str, ...]

    def __post_init__(self) -> None:
        ids = [identity for identity, _ in self.successors]
        if (any(type(identity) is not str or not identity for identity in (*ids, *self.retired))
                or len(set((*ids, *self.retired))) != len(ids) + len(self.retired)
                or any(type(facts) is not NativeHistoryReferenceFacts for _, facts in self.successors)):
            raise ValueError("invalid native history replacement identities")


@dataclass(frozen=True, slots=True)
class InitialSnapshotReferences:
    facts: NativeHistoryReplacementFacts
    check_current: Callable[[], None]


class SnapshotReferenceSource:
    capture_snapshot_references: Callable[[], InitialSnapshotReferences] | None = None


def message_snapshot_refs(message) -> tuple[ResultSnapshotRef, ...]:
    refs = list(getattr(message, "snapshot_refs", ()))
    for part in getattr(message, "parts", ()):
        refs.extend(getattr(part, "snapshot_refs", ()))
    # Only this explicit IR metadata field is a reference. Paths in arbitrary
    # text, structured results, or quoted source material never acquire leases.
    for item in getattr(message, "metadata", {}).get("result_snapshots", ()):
        refs.append(ResultSnapshotRef.from_dict(item))
    return tuple({ref.snapshot_id: ref for ref in refs}.values())


def turn_snapshot_refs(turn) -> tuple[ResultSnapshotRef, ...]:
    return tuple({ref.snapshot_id: ref for message in turn.messages
                  for ref in message_snapshot_refs(message)}.values())
