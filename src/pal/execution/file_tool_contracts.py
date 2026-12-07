"""Passive defaults, wire values, receipt and presentation contracts for text-file capabilities."""

from __future__ import annotations

from enum import IntEnum
from typing import Any, TypeAlias, TypeVar
import hashlib
import json

from pal.execution.contracts import CapabilityResult
from pal.execution.tool_facade import EffectReceipt
from pal.shared.diagnostics import diagnostic_text, exception_reason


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
