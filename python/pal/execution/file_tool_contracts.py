"""Passive defaults, wire values, receipt and presentation contracts for text-file capabilities."""

from __future__ import annotations

from collections.abc import Callable
from enum import IntEnum
from pathlib import Path
from typing import Any, Mapping, TypeAlias, TypeVar, TYPE_CHECKING
import difflib
import hashlib
import json

from pal.execution.contracts import CapabilityResult
from pal.execution.tool_facade import EffectReceipt
from pal.execution.session_state import FileDeliveryManifest, FileDeliverySpan, content_digest, count_text_lines
from pal.shared import RuntimeStatus
from pal.shared.diagnostics import diagnostic_text, exception_reason

if TYPE_CHECKING:
    from pal.execution.file_edit_contracts import Plan


DEFAULT_FILE_READ_LIMIT = 2000
MUTATION_LOCK_BUCKET_COUNT = 256


Range: TypeAlias = tuple[int, int]
Fragment: TypeAlias = tuple[int, int, int, int]
Span: TypeAlias = tuple[int, int, int, int, int]
SnapshotValue: TypeAlias = tuple[str, str, int, bool, int, int, bool]
LeaseValue: TypeAlias = tuple[str, str, str, int, tuple[Range, ...], tuple[Range, ...], tuple[str, ...], bool, bool, str, str, int, tuple[Fragment, ...]]
SessionValue: TypeAlias = tuple[str, int, int, tuple[tuple[str, int], ...], tuple[tuple[str, SnapshotValue], ...], tuple[tuple[str, LeaseValue], ...], bool]
StateValue: TypeAlias = tuple[SessionValue, ...]
DeliveryValue: TypeAlias = tuple[str, str, str, int, tuple[Span, ...], bool, bool, str, str, tuple[Range, ...], tuple[str, ...]]
ContextValue: TypeAlias = tuple[str, str, int, int]
BundleValue: TypeAlias = tuple[StateValue, tuple[tuple[str, ContextValue], ...]]
GrantValue: TypeAlias = tuple[str, str, int, tuple[Range, ...], bool, tuple[Fragment, ...], tuple[str, ...]]
FileQuery: TypeAlias = tuple[str, str, str]


class LogicalCode(IntEnum):
    OK = 0
    INVALID = 1
    RETIRED = 2
    MISSING = 3
    OVERFLOW = 4
    STALE = 5
    CLOSED = 6
    FULL = 7
    ALLOCATION_FAILED = 8
    INDETERMINATE = 9
    UNAVAILABLE = 10


class NativeLogicalError(RuntimeError):
    def __init__(self, operation: str, code: LogicalCode) -> None:
        super().__init__(f"logical execution {operation} refused: {code.name.lower()}")
        self.operation = operation
        self.code = code


T = TypeVar("T")


def _status(operation: str, code: int, *accepted: LogicalCode) -> LogicalCode:
    try:
        status = LogicalCode(code)
    except ValueError as exc:
        raise RuntimeError("unknown native logical execution status") from exc
    if status is not LogicalCode.OK and status not in accepted:
        raise NativeLogicalError(operation, status)
    return status


def _required_value(operation: str, receipt: tuple[int, T | None]) -> T:
    code, value = receipt
    _status(operation, code)
    if value is None:
        raise RuntimeError(f"native logical execution {operation} missing receipt")
    return value


def _optional_value(operation: str, receipt: tuple[int, T | None]) -> T | None:
    code, value = receipt
    _status(operation, code)
    return value


def _accepted(operation: str, receipt: tuple[int, bool | None], *accepted: LogicalCode) -> None:
    code, value = receipt
    status = _status(operation, code, *accepted)
    if status is LogicalCode.OK and value is not True:
        raise RuntimeError(f"native logical execution {operation} has no acceptance")


def _line(value: int) -> int:
    if not -(1 << 63) <= value < (1 << 63):
        raise ValueError("logical file line counter exceeds native signed range")
    return value


def _turn(value: int) -> int:
    if not 0 <= value < (1 << 64):
        raise ValueError("logical execution turn counter exceeds native range")
    return value


class FileRegistryError(ValueError):
    pass


def _fingerprint(value: object) -> str:
    return hashlib.sha256(json.dumps(value, sort_keys=True, separators=(',', ':')).encode()).hexdigest()


def _execution_error(exc):
    reason = exception_reason(exc)
    return {'status': 'error', 'llm_text': reason, 'text': reason,
        'structured': {'error_code': exc.error_code, **exc.details},
        'effect_receipt': {'outcome': exc.effect_receipt.outcome,
            'receipt': exc.effect_receipt.receipt} if exc.effect_receipt else None,
        'recovery_hint': exc.recovery_hint}


def _capability_payload(result):
    # Both Pal and standalone result types are dataclasses. Receipt is
    # a facade model only in Pal, so serialize that boundary explicitly.
    payload = {'status': result.status, 'llm_text': result.llm_text,
        'text': result.text, 'structured': result.structured,
        'recovery_hint': result.recovery_hint, 'context_delivery': result.context_delivery}
    receipt = result.effect_receipt
    payload['effect_receipt'] = ({'outcome': receipt.outcome, 'receipt': receipt.receipt}
                                 if receipt else None)
    return payload


# Error codes
ERR_FILE_NOT_FOUND = "FILE_NOT_FOUND"
ERR_UNSUPPORTED_TEXT_ENCODING = "UNSUPPORTED_TEXT_ENCODING"
ERR_INVALID_ARGUMENT = "INVALID_ARGUMENT"

FILE_READ_ERROR_MESSAGES: dict[str, str] = {
    ERR_FILE_NOT_FOUND: "The specified file does not exist.",
    ERR_UNSUPPORTED_TEXT_ENCODING: (
        "The file could not be decoded as UTF-8 text. "
        "Binary files, images, and PDFs are not supported by read_file. "
        "Use import_artifact with the local path to attach an image or process a document. "
        "For a channel-delivered artifact, use inspect_artifact_info to inspect its representations; "
        "inspect image pixels only when the image is already inline and the active model supports vision."
    ),
    ERR_INVALID_ARGUMENT: "offset and limit must be positive integers.",
}


def file_read_result(status: str, text: str, **structured: Any) -> CapabilityResult:
    delivery = structured.pop("_context_delivery", None)
    return CapabilityResult(
        status=status,
        llm_text=text,
        text=text,
        structured=structured,
        context_delivery=dict(delivery) if isinstance(delivery, dict) else None,
    )


MAX_CONTENT_BYTES = 1_000_000

ERR_MISSING_CONTENT = "MISSING_CONTENT"
ERR_MISSING_FILE_PATH = "MISSING_FILE_PATH"
ERR_NOT_A_FILE = "NOT_A_FILE"
ERR_NOT_READ = "NOT_READ"
ERR_PARTIAL_READ = "PARTIAL_READ"
ERR_PARENT_DIR_NOT_FOUND = "PARENT_DIR_NOT_FOUND"
ERR_PARENT_NOT_DIRECTORY = "PARENT_NOT_DIRECTORY"
ERR_STALE_FILE = "STALE_FILE"
ERR_BINARY_CONTENT = "BINARY_CONTENT"
ERR_CONTENT_TOO_LARGE = "CONTENT_TOO_LARGE"
ERR_WRITE_FAILED = "WRITE_FAILED"
ERR_READ_FAILED = "READ_FAILED"
ERR_FILE_CANCELLED = "FILE_CANCELLED"

FILE_WRITE_ERROR_MESSAGES: dict[str, str] = {
    ERR_FILE_CANCELLED: "File mutation cancelled before submission.",
    ERR_FILE_NOT_FOUND: "The specified file does not exist.",
    ERR_MISSING_CONTENT: "content is required and must be a string.",
    ERR_MISSING_FILE_PATH: "file_path is required.",
    ERR_NOT_A_FILE: "The specified path is not a regular file.",
    ERR_NOT_READ: "File has not been read yet. Read the complete file first before overwriting it.",
    ERR_PARTIAL_READ: "Only part of the file was read. Read the complete file before overwriting it.",
    ERR_PARENT_DIR_NOT_FOUND: "The parent directory does not exist.",
    ERR_PARENT_NOT_DIRECTORY: "The parent path exists but is not a directory.",
    ERR_STALE_FILE: "The current file version could not be confirmed against the read snapshot. Read it again before writing.",
    ERR_BINARY_CONTENT: "Content contains binary data (NUL bytes). Only UTF-8 text is supported.",
    ERR_CONTENT_TOO_LARGE: f"Content exceeds the maximum allowed size of {MAX_CONTENT_BYTES} bytes.",
    ERR_WRITE_FAILED: "Failed to write file.",
    ERR_READ_FAILED: "Could not read the file before writing.",
}


def file_write_error_result(status: str, error_code: str, *, effect_receipt: EffectReceipt | None = None, **structured: Any) -> CapabilityResult:
    payload: dict[str, Any] = {"error_code": error_code}
    payload.update(structured)
    text = FILE_WRITE_ERROR_MESSAGES[error_code]
    if structured.get("details"):
        text += "\nCause: " + diagnostic_text(structured["details"], limit=None)
    if structured.get("commit_uncertain"):
        text += "\nThe replacement may have committed before persistence failed. Read the current file before retrying."
    return CapabilityResult(status=status, text=text, llm_text=text, structured=payload, effect_receipt=effect_receipt)


# Passive file registry values and retained-result presentation.
LiveValue: TypeAlias = tuple[str, str, str, DeliveryValue]
SyncValue: TypeAlias = tuple[str, int, str, tuple[LiveValue, ...], tuple[str, ...], bool, tuple[str, ...] | None]
BeginValue: TypeAlias = tuple[str, int, str, str, bool]
AdmissionValue: TypeAlias = tuple[int, int, int, tuple[str, ...] | None]
FinishValue: TypeAlias = tuple[str, int, DeliveryValue | None]

_ERRORS = ('', 'File registry is closed', 'Invalid file scope', 'File scope capacity reached',
    'Invalid file synchronization', 'Stale file synchronization revision', 'Conflicting file synchronization revision',
    'File scope is closed', 'Invalid result identity', 'Retired authority cannot be resurrected',
    'Unknown staged file result', 'Invalid file manifest', 'Committed result identity is immutable',
    'Delivery changed file identity or version', 'Delivery added complete-file authority',
    'Delivery changed inherited authority', 'Delivery added unseen source text',
    'Synchronize current file context before execution', 'Operation was already executed; query its receipt',
    'Unknown file action', 'File scope has a running operation', 'Invalid file execution ticket',
    'Retired operation cannot be staged again', 'File arguments must be an object')


def _policy(error: int) -> None:
    if type(error) is not int or not 0 <= error < len(_ERRORS):
        raise RuntimeError('unknown native file registry policy status')
    if error:
        raise FileRegistryError(_ERRORS[error])


def _receipt(operation: str, result: tuple[int, int | None]) -> None:
    code, error = result
    _status(operation, code)
    if error is None:
        raise RuntimeError('missing native file registry receipt')
    _policy(error)


def _scope(scope: object) -> str:
    if not isinstance(scope, str) or not scope or len(scope) > 512:
        raise FileRegistryError('Invalid file scope')
    return scope


def _identity(value: object) -> object:
    # Encode Python JSON-value equality for immutable result identities.
    # bool, integral float and int compare equally; list/tuple do not. Tags
    # preserve user dictionary keys without inventing a second proof policy.
    if value is None:
        return ('none',)
    if isinstance(value, str):
        return ('text', value)
    if isinstance(value, (bool, int)):
        return ('number', int(value))
    if isinstance(value, float):
        return ('number', int(value) if value.is_integer() else value)
    if isinstance(value, dict):
        return ('object', tuple((key, _identity(item)) for key, item in sorted(value.items())))
    if isinstance(value, (list, tuple)):
        return ('list' if isinstance(value, list) else 'tuple', tuple(_identity(item) for item in value))
    raise FileRegistryError('Invalid result identity')


def _delivery(value: Mapping[str, Any] | None) -> DeliveryValue:
    manifest = FileDeliveryManifest.from_dict(value)
    if manifest is None:
        raise FileRegistryError('Invalid file manifest')
    return ('', manifest.file_key, manifest.digest, _line(manifest.total_lines),
        tuple((_line(s.start_line), _line(s.end_line), _line(s.visible_start_in_line),
               _line(s.visible_end_in_line), _line(s.line_length)) for s in manifest.spans),
        manifest.empty_file, manifest.complete_file, manifest.operation, manifest.before_digest,
        tuple((_line(a), _line(b)) for a, b in manifest.inherited_ranges), manifest.parent_result_ids)

def retained_failure(retained: tuple[Any, ...], exc: Exception) -> dict[str, Any]:
    stage, uv_error, system_error, applied, synced, cancellation, started, failure, owner_code, digest, total = retained
    # This is the exact native operation receipt, already retained
    # before Portal conversion. A presentation failure cannot turn a
    # known replacement into a blind retry.
    reason = 'File execution finished, but presenting its result failed; inspect the retained receipt before retrying.'
    return {'status': 'error', 'text': reason, 'llm_text': reason,
        'structured': {'error_code': 'FILE_PRESENTATION_FAILED', 'presentation_failure': str(exc),
            'stage': stage, 'uv_error': uv_error, 'system_error': system_error, 'applied': applied,
            'directory_synced': synced, 'work_started': started, 'cancellation': cancellation,
            'native_failure': failure, 'owner_code': owner_code, 'digest': digest, 'total_lines': total},
        'effect_receipt': {'outcome': 'applied' if applied else 'unknown' if started else 'not_started', 'receipt': {}},
        'recovery_hint': 'Read the current file and reconcile this operation; do not repeat an applied write.'}


def sync_request(scope: object, revision: object, live: object, pending: object = (),
                 closed: object = False, visible: object = None) -> SyncValue:
    scope = _scope(scope)
    if (type(revision) is not int or revision < 0 or not isinstance(live, dict)
            or type(closed) is not bool or not isinstance(pending, (list, tuple))
            or not all(isinstance(oid, str) and oid for oid in pending)
            or (visible is not None and (not isinstance(visible, (list, tuple))
                or not all(isinstance(rid, str) and rid for rid in visible)))):
        raise FileRegistryError('Invalid file synchronization')
    fingerprint = _fingerprint([live, list(pending), closed, visible])
    values: list[LiveValue] = []
    for result, item in live.items():
        if (not isinstance(result, str) or not result or not isinstance(item, dict)
                or not isinstance(item.get('operation_id'), str) or not item['operation_id']):
            raise FileRegistryError('Invalid result identity')
        values.append((result, item['operation_id'], json.dumps(_identity(item), separators=(',', ':')),
                       _delivery(item['manifest'])))
    return (scope, _turn(revision), fingerprint, tuple(values), tuple(pending), closed,
        tuple(visible) if visible is not None else None)


# Read/write input values and result presentation. Path resolution remains
# the caller-supplied existing FileState resolver; this module does no I/O.
def validate_read_blocks(args: dict[str, Any]) -> str | None:
    """Return an error message when the ranges argument is malformed."""

    ranges = args.get("ranges")
    if ranges in (None, ""):
        return None
    if not isinstance(ranges, (list, tuple)) or not ranges:
        return "ranges must be a non-empty list of {offset, limit} blocks."
    for item in ranges:
        if not isinstance(item, Mapping) and not hasattr(item, "offset"):
            return "each ranges entry must be an object with offset and limit."
        block_offset = item.get("offset") if isinstance(item, Mapping) else getattr(item, "offset", None)
        block_limit = item.get("limit") if isinstance(item, Mapping) else getattr(item, "limit", None)
        if _positive_int(block_offset, default=1) is None or _positive_int(block_limit, default=DEFAULT_FILE_READ_LIMIT) is None:
            return "each ranges entry needs positive integer offset and limit."
    return None


def _positive_int(value: Any, *, default: int) -> int | None:
    if value is None or value == "":
        return default
    if isinstance(value, bool):
        return None
    try:
        parsed = int(value)
    except (TypeError, ValueError):
        return None
    if parsed < 1:
        return None
    return parsed


def _used_explicit_ranges(args: dict[str, Any]) -> bool:
    ranges = args.get("ranges")
    return bool(ranges) and isinstance(ranges, (list, tuple))


def _requested_blocks(
    args: dict[str, Any],
    default_offset: int,
    default_limit: int,
) -> tuple[tuple[int, int], ...]:
    """Resolve requested (offset, limit) blocks; ranges wins over offset/limit."""

    ranges = args.get("ranges")
    if not _used_explicit_ranges(args):
        _ = ranges
        return ((default_offset, default_limit),)
    assert isinstance(ranges, (list, tuple))
    blocks: list[tuple[int, int]] = []
    for item in ranges:
        if isinstance(item, Mapping):
            block_offset = _positive_int(item.get("offset"), default=1)
            block_limit = _positive_int(item.get("limit"), default=DEFAULT_FILE_READ_LIMIT)
        else:
            block_offset = _positive_int(getattr(item, "offset", None), default=1)
            block_limit = _positive_int(getattr(item, "limit", None), default=DEFAULT_FILE_READ_LIMIT)
        if block_offset is None or block_limit is None:
            continue
        blocks.append((block_offset, block_limit))
    return tuple(blocks) or ((default_offset, default_limit),)


def prepare_read_input(args: dict[str, Any], resolve_path: Callable[[str], Path]) -> tuple[Path, int, int] | CapabilityResult:
    file_path = str(args.get("file_path") or args.get("path") or "").strip()
    blocks_error = validate_read_blocks(args)
    offset = _positive_int(args.get("offset"), default=1)
    limit = _positive_int(args.get("limit"), default=DEFAULT_FILE_READ_LIMIT)
    if offset is None or limit is None:
        msg = FILE_READ_ERROR_MESSAGES[ERR_INVALID_ARGUMENT]
        return file_read_result(
            RuntimeStatus.INVALID,
            msg,
            error_code=ERR_INVALID_ARGUMENT,
            offset=args.get("offset"),
            limit=args.get("limit"),
        )
    if blocks_error is not None:
        return file_read_result(
            RuntimeStatus.INVALID,
            blocks_error,
            error_code=ERR_INVALID_ARGUMENT,
        )

    if not file_path:
        return file_read_result(RuntimeStatus.INVALID, "file_path is required.", error_code="MISSING_FILE_PATH")

    resolved = resolve_path(file_path)
    return resolved, offset, limit


def validate_write_content(content: str) -> CapabilityResult | None:
    if "\x00" in content:
        return file_write_error_result(RuntimeStatus.INVALID, ERR_BINARY_CONTENT)
    content_bytes = len(content.encode("utf-8"))
    if content_bytes > MAX_CONTENT_BYTES:
        return file_write_error_result(
            RuntimeStatus.INVALID,
            ERR_CONTENT_TOO_LARGE,
            content_bytes=content_bytes,
            max_bytes=MAX_CONTENT_BYTES,
        )
    return None


def present_write(
    resolved: Path,
    content: str,
    *,
    old_content: str,
    created: bool,
    parent_result_ids: tuple[str, ...],
    plan: Plan | None = None,
) -> CapabilityResult:
    bytes_written = len(content.encode("utf-8"))
    operation = "create" if created else "update"
    action = "Created" if created else "Updated"
    patch = plan.patch if plan is not None else "".join(
        difflib.unified_diff(
            old_content.splitlines(keepends=True),
            content.splitlines(keepends=True),
            fromfile=str(resolved),
            tofile=str(resolved),
            n=3,
        )
    )
    text = f"{action} {resolved} ({bytes_written} bytes)"
    total_lines = plan.total_lines if plan is not None else count_text_lines(content)
    proof_length = max(1, len(text))
    manifest = FileDeliveryManifest(
        file_key=str(resolved),
        digest=plan.digest if plan is not None else content_digest(content),
        total_lines=total_lines,
        spans=(
            (
                FileDeliverySpan(
                    start_offset=0,
                    end_offset=proof_length,
                    start_line=1,
                    end_line=total_lines,
                    visible_start_in_line=0,
                    visible_end_in_line=proof_length,
                    line_length=proof_length,
                ),
            )
            if total_lines > 0
            else ()
        ),
        empty_file=(content == ""),
        operation="write",
        before_digest=("" if created else plan.before_digest if plan is not None else content_digest(old_content)),
        parent_result_ids=parent_result_ids,
        complete_file=True,
    )
    return CapabilityResult(
        status=RuntimeStatus.OK,
        text=text,
        llm_text=text,
        structured={
            "file_path": str(resolved),
            "bytes_written": bytes_written,
            "created": created,
            "encoding": "utf-8",
            "operation": operation,
            "patch": patch,
        },
        context_delivery=manifest.to_dict(),
    )


def prepare_write_input(args: dict[str, Any], resolve_path: Callable[[str], Path]) -> tuple[Path, str] | CapabilityResult:
    file_path = str(args.get("file_path") or "").strip()
    content = args.get("content")

    if not file_path:
        return file_write_error_result(RuntimeStatus.INVALID, ERR_MISSING_FILE_PATH)
    if not isinstance(content, str):
        return file_write_error_result(RuntimeStatus.INVALID, ERR_MISSING_CONTENT, file_path=file_path)

    content_err = validate_write_content(content)
    if content_err is not None:
        return content_err

    try:
        resolved = resolve_path(file_path)
    except (OSError, ValueError) as exc:
        return file_write_error_result(RuntimeStatus.INVALID, ERR_WRITE_FAILED, file_path=file_path, details=exception_reason(exc))
    return resolved, content


def text_line_starts(content: str) -> tuple[int, ...]:
    """Return character offsets for the logical lines used by file_read."""

    starts: list[int] = []
    cursor = 0
    for line in content.splitlines(keepends=True):
        starts.append(cursor)
        cursor += len(line)
    return tuple(starts)


def line_number_at_offset(content: str, offset: int) -> int:
    """Return the 1-based logical line containing an insertion point."""

    lines = content.splitlines(keepends=True)
    if not lines:
        return 1
    position = min(max(0, int(offset)), len(content))
    cursor = 0
    for index, line in enumerate(lines, start=1):
        end = cursor + len(line)
        if position < end:
            return index
        cursor = end
    return len(lines)


def line_range_for_offsets(
    content: str,
    start_offset: int,
    end_offset: int,
) -> tuple[int, int]:
    """Map an exact character interval to every logical line it can affect."""

    lines = content.splitlines(keepends=True)
    if not lines:
        return (1, 1)
    start = min(max(0, int(start_offset)), len(content))
    end = min(max(start, int(end_offset)), len(content))
    start_line = line_number_at_offset(content, start)
    if end == start:
        return (start_line, start_line)
    end_line = line_number_at_offset(content, end - 1)

    # Consuming a line terminator can join or restructure the following line.
    # splitlines(keepends=True) recognizes LF, CRLF, CR and the other Unicode
    # line boundaries, unlike counting only ``\n``.
    cursor = 0
    for index, line in enumerate(lines, start=1):
        cursor += len(line)
        if end == cursor and index < len(lines):
            if line.endswith(("\n", "\r", "\v", "\f", "\x1c", "\x1d", "\x1e", "\x85", "\u2028", "\u2029")):
                end_line = index + 1
            break
    return (start_line, max(start_line, end_line))
