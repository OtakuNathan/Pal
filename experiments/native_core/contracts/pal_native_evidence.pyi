"""Shared v1 writer; python_edge.hpp specifies the comparable fields and order.

One serialized owner per writer. Both producers supply actual observations,
not expected fixture values. The writer owns lane IDs, normalization, payload
construction and artifact storage; it retains no borrowed mutable input after a
call. The return ID identifies that observation for immediate causal links.
A bad field/link, capture loss or I/O error makes completion impossible; abort
and preserve diagnostics. No writer error changes an effect's known extent.
"""
from collections.abc import Sequence
from pathlib import Path
from typing import Literal, TypeAlias

JSON: TypeAlias = None | bool | int | float | str | list['JSON'] | dict[str, 'JSON']
Lane: TypeAlias = Literal['resident', 'history', 'provider', 'tool', 'outbox', 'delivery', 'closure']
Id: TypeAlias = tuple[int, Lane, int]  # incarnation, lane, ordinal; both numbers 1-based
Causes: TypeAlias = Sequence[Id]
Subject: TypeAlias = tuple[str | None, int | None, int | None]  # turn, generation, round

class EvidenceWriter:
    # Resident fields are the observed per-Mark projection (before relabeling),
    # from project_resident on native or equivalent Python scheduler decisions.
    def resident(self, fields: Sequence[JSON], causes: Causes) -> Id: ...
    def history(self, subject: Subject, boundary: str, ordered_turns: JSON, causes: Causes) -> Id: ...
    def provider(self, subject: Subject, body: bytes | JSON, prefix: JSON, ordered_tools: JSON,
                 replay: JSON, route: JSON, causes: Causes) -> Id: ...
    def tool(self, subject: Subject, stage: str, call_id: str, name: str, value: JSON, causes: Causes) -> Id: ...
    def outbox(self, subject: Subject, stage: str, reply_id: str | None, binding: JSON,
               text: str, causes: Causes) -> Id: ...
    def delivery(self, subject: Subject, stage: str, reply_id: str, status: JSON, causes: Causes) -> Id: ...
    def closure(self, subject: Subject, exit_kind: Literal['completed', 'interrupted', 'aborted'],
                memory: Literal['closed', 'pending', 'unconfirmed'],
                point: Literal['not_attempted', 'saved', 'degraded', 'unconfirmed'],
                fault: str | None, extent: Literal['applied', 'not_applied', 'uncertain'],
                fenced: bool, causes: Causes) -> Id: ...
    def seal_restart_cut(self) -> None:
        """Make the observed prefix recoverable for next incarnation; not finalization.
        Only after success AND a durable round point may the producer signal readiness.
        """
        ...
    def finish(self) -> None:
        """Finalize and close after all observations; incomplete evidence cannot succeed."""
        ...
    def abort(self) -> None:
        """Close without marking complete; retain any sealed restart cut and diagnostic."""
        ...

def open_writer(evidence_dir: Path, origin: Literal['native', 'reference'], script: str,
                wire: str, corpus_sha256: str, *, resume: bool) -> EvidenceWriter:
    """Fresh destination, or resume the matching sealed cut after writer exit.
    Validate identity and increment incarnation on resume. Refuse overlapping
    owners, incomplete unsealed input or overwriting an existing complete run.
    """
    ...
