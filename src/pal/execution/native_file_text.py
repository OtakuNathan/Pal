"""Typed presentation codec for native mutation plans; performs no text planning."""
from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
from typing import Any, Protocol, TypeAlias, cast

from pal.execution.contracts import CapabilityResult
from pal.execution.file_edit_contracts import EDIT_ERROR_MESSAGES, edit_error_result, validate_edit_input
from pal.execution.file_state import FileState, SessionFileStateCache
from pal.execution.native_logical_state import NativeLogicalState
from pal.shared import RuntimeStatus

Ranges: TypeAlias = tuple[tuple[int, int], ...]
EditWire: TypeAlias = tuple[bytes, bytes, bool, bool]
Request: TypeAlias = tuple[int, str, bytes, bytes, bool, Ranges, tuple[EditWire, ...]]
Failure: TypeAlias = tuple[int, int, Ranges, Ranges, tuple[int, ...]]
Reply: TypeAlias = tuple[int, int, bytes, bytes, str, str, int, int, tuple[int, ...], tuple[Failure, ...], Ranges, Ranges, int]


class NativeTextBinding(Protocol):
    def file_registry_text(self, request: Request) -> tuple[int, Reply | None]: ...


class FilePlanError(RuntimeError):
    """A refused text plan has performed no file effect."""
    def __init__(self, message: str, *, cancellation: int = 0):
        super().__init__(message)
        self.cancellation = cancellation


@dataclass(frozen=True)
class Plan:
    content: str
    patch: str
    before_digest: str
    digest: str
    total_lines: int
    match_count: int
    applied: tuple[int, ...]
    failures: tuple[Failure, ...]
    standalone: Ranges
    inherited: Ranges

    def errors(self, covered: Ranges) -> dict[int, CapabilityResult]:
        result = {}
        codes = ('', 'NOT_FOUND_MATCH', 'MULTIPLE_MATCHES', 'PARTIAL_READ', 'OVERLAPPING_EDITS', 'NO_CHANGE')
        statuses = ('', RuntimeStatus.ERROR, RuntimeStatus.ERROR, RuntimeStatus.FORBIDDEN, RuntimeStatus.INVALID, RuntimeStatus.INVALID)
        for index, (kind, count, required, _, conflicts) in enumerate(self.failures):
            if not kind:
                continue
            if kind not in range(1, len(codes)):
                raise RuntimeError('unknown native edit plan error')
            code = codes[kind]
            fields: dict[str, Any] = {'error_code': code}
            if kind == 2:
                fields['match_count'] = count
            if kind == 3:
                fields.update(required_line_ranges=[list(r) for r in required], covered_line_ranges=[list(r) for r in covered])
            if kind == 4:
                fields.update(conflicting_edit_indices=list(conflicts), conflicting_edit_index=min(conflicts))
            text = ('Overlapping edits were not applied.' if kind == 4 else
                    'These edits together make no change.' if kind == 5 else EDIT_ERROR_MESSAGES[code])
            result[index] = edit_error_result(statuses[kind], text, **fields)
        return result


def _prepare(cache: object, path: Path, before: str, after: str, edits: list[Any] | None, state: FileState | None) -> Plan | None:
    if not isinstance(cache, SessionFileStateCache) or not isinstance(cache.backend, NativeLogicalState):
        return None
    def text_field(item: Any, key: str) -> bytes:
        value = item.get(key) if isinstance(item, dict) else None
        return value.encode('utf-8') if isinstance(value, str) else b''
    wire: tuple[EditWire, ...] = () if edits is None else tuple((
        text_field(item, 'old_string'), text_field(item, 'new_string'),
        bool(item.get('replace_all', False)) if isinstance(item, dict) else False,
        validate_edit_input(item) is None,
    ) for item in edits)
    request: Request = (int(edits is not None), str(path), before.encode('utf-8'), after.encode('utf-8'),
        bool(state and state.full_view), state.covered_ranges if state else (), wire)
    code, value = cache.backend.file_text_plan(request)
    if code:
        raise FilePlanError(f'native mutation plan refused (code={code})')
    if value is None:
        raise FilePlanError('missing native mutation plan receipt')
    return decode_plan(value)


def decode_plan(value: Reply) -> Plan:
    stage, error, content, patch, before_digest, digest, total, matches, applied, failures, standalone, inherited, cancellation = value
    if stage or error or cancellation:
        raise FilePlanError('File mutation plan cancelled.' if cancellation else f'native file mutation planning failed (stage={stage}, error={error})', cancellation=cancellation)
    return Plan(content.decode('utf-8'), patch.decode('utf-8'), before_digest, digest, total, matches, applied, failures, standalone, inherited)


def prepare_edit(cache: object, path: Path, before: str, edits: list[Any], state: FileState) -> Plan | None:
    return _prepare(cache, path, before, '', edits, state)


def prepare_write(cache: object, path: Path, before: str, after: str) -> Plan | None:
    return _prepare(cache, path, before, after, None, None)


def remember(cache: SessionFileStateCache, path: Path, plan: Plan) -> None:
    cast(NativeLogicalState, cache.backend).set_file_snapshot(execution_lifetime_id=cache.context.execution_lifetime_id,
        file_key=str(path), digest=plan.digest, total_lines=plan.total_lines, complete=True)
