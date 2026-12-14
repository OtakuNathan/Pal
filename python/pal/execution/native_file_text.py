"""Typed presentation codec for native mutation plans; performs no text planning."""
from __future__ import annotations

from pathlib import Path
from typing import Any, cast

from pal.execution.file_state import FileState, SessionFileStateCache
from pal.execution.native_logical_state import NativeLogicalState

# Compatibility spellings for the passive plan contract.
from pal.execution.file_edit_contracts import (
    Ranges as Ranges, EditWire as EditWire, Request as Request, Failure as Failure,
    Reply as Reply, NativeTextBinding as NativeTextBinding, FilePlanError as FilePlanError,
    Plan as Plan, decode_plan as decode_plan,
    validate_edit_input as validate_edit_input, edit_error_result as edit_error_result,
    EDIT_ERROR_MESSAGES as EDIT_ERROR_MESSAGES,
)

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


def prepare_edit(cache: object, path: Path, before: str, edits: list[Any], state: FileState) -> Plan | None:
    return _prepare(cache, path, before, '', edits, state)


def prepare_write(cache: object, path: Path, before: str, after: str) -> Plan | None:
    return _prepare(cache, path, before, after, None, None)


def remember(cache: SessionFileStateCache, path: Path, plan: Plan) -> None:
    cast(NativeLogicalState, cache.backend).set_file_snapshot(execution_lifetime_id=cache.context.execution_lifetime_id,
        file_key=str(path), digest=plan.digest, total_lines=plan.total_lines, complete=True)
