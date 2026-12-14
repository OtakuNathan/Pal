"""Literal argv contract of the reference oracle child.

``python_edge.hpp`` builds ``ReferenceLaunch{executable, arguments}`` from an
``EdgeConfig``; this module validates exactly the arguments it promises so a bad
launch fails before any fixture or resident effect. The argument order is part of
that boundary: script, wire, package, digest, recovery root, evidence directory,
capacity.
"""
from __future__ import annotations

from collections.abc import Sequence
from dataclasses import dataclass
from pathlib import Path

REPLAY_NAMES: tuple[str, ...] = (
    "ordinary",
    "priority_and_barriers",
    "stale_teardown",
    "stop_before_accept",
    "stop_after_accept",
    "restart",
    "revoked_tool",
    "outbox_rejection",
    "remote_failure",
    "transport_loss",
    "long_history",
)
WIRE_NAMES: tuple[str, ...] = ("openai_completion", "anthropic_messages")
ARGUMENT_COUNT = 7
_HEX_DIGITS = frozenset("0123456789abcdef")


class ReferenceInputError(ValueError):
    """Invalid launch arguments or inputs; never a run result."""


@dataclass(frozen=True, slots=True)
class ReferenceArguments:
    """Validated, absolute-path child configuration."""

    script: str
    wire: str
    package: Path
    sha256: str
    recovery_root: Path
    evidence_dir: Path
    capacity: int


def _absolute_path(value: str, field: str) -> Path:
    text = str(value or "").strip()
    if not text or "\x00" in text:
        raise ReferenceInputError(f"{field} must be a non-empty path")
    path = Path(text)
    if not path.is_absolute():
        raise ReferenceInputError(f"{field} must be absolute: {text}")
    return path


def _capacity(value: str) -> int:
    text = str(value or "")
    if not text.isdigit() or text.startswith("0"):
        raise ReferenceInputError(f"capacity must be a positive decimal integer: {text!r}")
    capacity = int(text)
    if capacity <= 0:
        raise ReferenceInputError(f"capacity must be positive: {text!r}")
    return capacity


def _sha256(value: str) -> str:
    text = str(value or "")
    if len(text) != 64 or any(character not in _HEX_DIGITS for character in text):
        raise ReferenceInputError(
            "package digest must be 64 lowercase hexadecimal characters"
        )
    return text


def _inside(path: Path, root: Path) -> bool:
    try:
        path.relative_to(root)
    except ValueError:
        return False
    return True


def parse_arguments(argv: Sequence[str]) -> ReferenceArguments:
    """Validate the literal arguments; raise :class:`ReferenceInputError`."""
    if isinstance(argv, (str, bytes)):
        raise ReferenceInputError("argv must be a sequence of arguments, not a string")
    arguments = [str(item) for item in argv]
    if len(arguments) != ARGUMENT_COUNT:
        raise ReferenceInputError(
            f"expected {ARGUMENT_COUNT} arguments, received {len(arguments)}"
        )
    script, wire, package_text, digest, root_text, evidence_text, capacity_text = arguments
    if script not in REPLAY_NAMES:
        raise ReferenceInputError(f"unknown replay script: {script!r}")
    if wire not in WIRE_NAMES:
        raise ReferenceInputError(f"unknown wire shape: {wire!r}")
    package = _absolute_path(package_text, "package")
    if not package.is_file():
        raise ReferenceInputError(f"package is not a readable file: {package}")
    recovery_root = _absolute_path(root_text, "recovery root")
    evidence_dir = _absolute_path(evidence_text, "evidence directory")
    if recovery_root == evidence_dir:
        raise ReferenceInputError("recovery root and evidence directory must differ")
    if _inside(package, recovery_root) or _inside(package, evidence_dir):
        raise ReferenceInputError("the immutable package must live outside this run's roots")
    return ReferenceArguments(
        script=script,
        wire=wire,
        package=package,
        sha256=_sha256(digest),
        recovery_root=recovery_root,
        evidence_dir=evidence_dir,
        capacity=_capacity(capacity_text),
    )
