"""Selected Manager-side native checkpoint validation; no role execution or replay policy."""
from __future__ import annotations

import errno
import json
from enum import IntEnum
from pathlib import Path
from typing import Any, Mapping, Protocol, cast

from pal.bunshin.checkpoint import AgentSessionCheckpointError
from pal.foundation.native_contracts import bind_native_factory


class _Owner(Protocol):
    def seal(self, root: str, payload: str) -> tuple[int, int, str, str]: ...
    def inventory_current(self, root: str) -> tuple[tuple[int, int, int, int, int, str], tuple[str, ...]]: ...
    def retire_current(self, root: str, session: str) -> tuple[int, int, int, int, int, str]: ...
    def read_current(self, root: str, session: str) -> tuple[int, int, int, int, int, str]: ...
    def publish_current(self, root: str, session: str, raw: str) -> tuple[int, int, int, int, int, str]: ...
    def admit_public(self, envelope: str) -> tuple[int, str, str]: ...
    def authenticate(self, root: str, envelope: str) -> tuple[int, str, str]: ...


class _Module(Protocol):
    ROLE_CHECKPOINT_AUTH_ENABLED: int
    def RoleCheckpointAuthentication(self, version: int) -> _Owner: ...


class FileCode(IntEnum):
    OK = 0
    ABSENT = 1
    INVALID_PATH = 2
    INVALID_RECORD = 3
    IDENTITY_MISMATCH = 4
    IO = 5
    CHANGED = 6
    INVALID_VERSION = 7


class FileExtent(IntEnum):
    NOT_APPLIED = 0
    COMMITTED = 1
    UNKNOWN = 2


class RoleCheckpointIOError(OSError):
    """Physical checkpoint effect failure with the exact known extent."""

    def __init__(self, system: int, stage: int, extent: FileExtent, cleanup: int, operation: str = "publication") -> None:
        super().__init__(system or errno.EIO, f"Native current-checkpoint {operation} failed")
        self.stage = stage
        self.extent = extent
        self.cleanup = cleanup


class NativeRoleCheckpointOpener:
    def __init__(self, module: object) -> None:
        native = cast(_Module, module)
        factory = bind_native_factory(
            lambda: ((native.ROLE_CHECKPOINT_AUTH_ENABLED,), native.RoleCheckpointAuthentication),
            (6,), "native role checkpoint authentication unavailable",
        )
        self._owner = factory(6)

    @staticmethod
    def _encode(checkpoint: Mapping[str, Any]) -> str:
        try:
            return json.dumps(dict(checkpoint), ensure_ascii=False, separators=(",", ":"), allow_nan=False)
        except (TypeError, ValueError) as exc:
            raise AgentSessionCheckpointError("manager-selected agent continuation has an invalid public envelope") from exc

    def _admit_public(self, raw: str) -> None:
        if not isinstance(raw, str):
            raise AgentSessionCheckpointError("manager-selected agent continuation has an invalid public envelope")
        code, plaintext, field = self._owner.admit_public(raw)
        if code == 1:
            raise AgentSessionCheckpointError("native role checkpoint validation ABI unavailable")
        if code != 0 or plaintext or field:
            detail = f" ({field})" if field else ""
            raise AgentSessionCheckpointError(f"manager-selected agent continuation has an invalid public envelope{detail}")

    def normalize(self, checkpoint: Mapping[str, Any]) -> dict[str, Any]:
        value = dict(checkpoint)
        self._admit_public(self._encode(value))
        return value

    def seal(self, runtime_root: Any, payload: Mapping[str, Any]) -> dict[str, Any]:
        try:
            raw = json.dumps(dict(payload), ensure_ascii=False, sort_keys=True,
                             separators=(",", ":"), allow_nan=False)
        except (TypeError, ValueError) as exc:
            raise AgentSessionCheckpointError("native role checkpoint private record is invalid") from exc
        code, system, envelope, field = self._owner.seal(str(Path(runtime_root)), raw)
        if code == 1:
            raise AgentSessionCheckpointError("native role checkpoint validation ABI unavailable")
        if code == 9:
            raise AgentSessionCheckpointError(f"runtime snapshot identity does not match coroutine {field}")
        if code == 10:
            raise AgentSessionCheckpointError(f"native role checkpoint counter {field} is invalid")
        if code == 11:
            raise AgentSessionCheckpointError(f"native role checkpoint cannot be sealed (system={system})")
        if code == 8:
            detail = f" ({field})" if field else ""
            raise AgentSessionCheckpointError(f"native role checkpoint runtime snapshot is invalid{detail}")
        if code == 6:
            raise AgentSessionCheckpointError("native role checkpoint contains no coroutine state")
        if code == 7:
            raise AgentSessionCheckpointError("native role checkpoint contains no runtime snapshot")
        if code != 0:
            raise AgentSessionCheckpointError("native role checkpoint private record is invalid")
        if system or field or not envelope:
            raise AgentSessionCheckpointError("native role checkpoint seal receipt is invalid")
        try:
            value = json.loads(envelope)
        except ValueError as exc:
            raise AgentSessionCheckpointError("native role checkpoint seal receipt is invalid") from exc
        if not isinstance(value, dict):
            raise AgentSessionCheckpointError("native role checkpoint seal receipt is invalid")
        return value

    def inventory_current(self, runtime_root: Path) -> tuple[str, ...]:
        receipt, sessions = self._owner.inventory_current(str(runtime_root))
        code, stage, system, extent, cleanup, raw = receipt
        if extent != FileExtent.NOT_APPLIED or raw or (code != FileCode.OK and sessions):
            raise AgentSessionCheckpointError("native role checkpoint inventory receipt is invalid")
        if code == FileCode.ABSENT and not system and not cleanup:
            return ()
        if code == FileCode.OK and not system and not cleanup and tuple(sorted(set(sessions))) == sessions:
            return sessions
        if code == FileCode.INVALID_VERSION:
            raise AgentSessionCheckpointError("native role checkpoint validation ABI unavailable")
        raise RoleCheckpointIOError(system, stage, FileExtent.NOT_APPLIED, cleanup, "inventory")

    def retire_current(self, runtime_root: Path, session: str) -> None:
        code, stage, system, extent, cleanup, raw = self._owner.retire_current(str(runtime_root), session)
        if not raw and not system and not cleanup and (
            (code == FileCode.OK and extent == FileExtent.COMMITTED)
            or (code == FileCode.ABSENT and extent == FileExtent.NOT_APPLIED)
        ):
            return
        if code == FileCode.INVALID_VERSION:
            raise AgentSessionCheckpointError("native role checkpoint validation ABI unavailable")
        try:
            effect = FileExtent(extent)
        except ValueError:
            effect = FileExtent.UNKNOWN
        raise RoleCheckpointIOError(system, stage, effect, cleanup, "retirement")

    def read_current(self, runtime_root: Path, session: str) -> dict[str, Any] | None:
        code, stage, system, extent, cleanup, raw = self._owner.read_current(str(runtime_root), session)
        if extent != FileExtent.NOT_APPLIED or cleanup or (code != FileCode.OK and raw):
            raise AgentSessionCheckpointError("native role checkpoint receipt is invalid")
        if code == FileCode.ABSENT and not system:
            return None
        if code == FileCode.INVALID_VERSION:
            raise AgentSessionCheckpointError("native role checkpoint validation ABI unavailable")
        if code == FileCode.INVALID_RECORD:
            raise AgentSessionCheckpointError("manager-selected agent continuation has an invalid public envelope")
        if code == FileCode.IDENTITY_MISMATCH:
            raise AgentSessionCheckpointError("logical-coroutine checkpoint has the wrong identity")
        if code == FileCode.INVALID_PATH:
            raise AgentSessionCheckpointError("logical-coroutine checkpoint is not a regular file")
        if code != FileCode.OK or system:
            raise AgentSessionCheckpointError(f"logical-coroutine checkpoint is unreadable (native stage={stage}, system={system})")
        return self._decode_admitted(raw)

    def publish_current(self, runtime_root: Path, session: str, checkpoint: Mapping[str, Any]) -> None:
        try:
            # Match the legacy current-file representation; the Native
            # file owner admits these exact lexemes before writing.
            raw = json.dumps(dict(checkpoint), ensure_ascii=False, sort_keys=True, allow_nan=False)
        except (TypeError, ValueError) as exc:
            raise AgentSessionCheckpointError("manager-selected agent continuation has an invalid public envelope") from exc
        code, stage, system, extent, cleanup, returned = self._owner.publish_current(str(runtime_root), session, raw)
        if returned:
            raise AgentSessionCheckpointError("native role checkpoint receipt is invalid")
        if code == FileCode.OK and extent == FileExtent.COMMITTED and not system and not cleanup:
            return
        if code == FileCode.INVALID_VERSION:
            raise AgentSessionCheckpointError("native role checkpoint validation ABI unavailable")
        if code == FileCode.INVALID_RECORD and extent == FileExtent.NOT_APPLIED:
            raise AgentSessionCheckpointError("manager-selected agent continuation has an invalid public envelope")
        if code == FileCode.IDENTITY_MISMATCH and extent == FileExtent.NOT_APPLIED:
            raise AgentSessionCheckpointError("worker checkpoint output has the wrong logical coroutine identity")
        if code == FileCode.INVALID_PATH and extent == FileExtent.NOT_APPLIED:
            raise AgentSessionCheckpointError("logical-coroutine checkpoint is not a regular file")
        try:
            effect = FileExtent(extent)
        except ValueError:
            effect = FileExtent.UNKNOWN
        raise RoleCheckpointIOError(system, stage, effect, cleanup)

    def decode(self, raw: str) -> dict[str, Any]:
        # Verify original stored lexemes before JSON can collapse duplicate
        # members or coerce a number. Only the admitted detached DTO returns.
        self._admit_public(raw)
        return self._decode_admitted(raw)

    @staticmethod
    def _decode_admitted(raw: str) -> dict[str, Any]:
        try:
            value = json.loads(raw)
        except ValueError as exc:
            raise AgentSessionCheckpointError("native role checkpoint receipt is invalid") from exc
        if not isinstance(value, dict):
            raise AgentSessionCheckpointError("native role checkpoint receipt is invalid")
        return value

    def open(self, runtime_root: Any, checkpoint: Mapping[str, Any], *, read_only: bool = False) -> dict[str, Any]:
        # Authentication never creates a key, regardless of the caller's
        # storage mode. The worker/setup owns key materialization.
        _ = read_only
        raw = self._encode(checkpoint)
        code, private, field = self._owner.authenticate(str(Path(runtime_root)), raw)
        if code == 4:
            raise AgentSessionCheckpointError(f"manager-selected agent continuation has a mismatched encrypted {field}")
        if code == 6:
            raise AgentSessionCheckpointError("manager-selected agent continuation contains no coroutine state")
        if code == 7:
            raise AgentSessionCheckpointError("manager-selected agent continuation contains no runtime snapshot")
        if code == 1:
            raise AgentSessionCheckpointError("native role checkpoint validation ABI unavailable")
        if code == 2:
            detail = f" ({field})" if field else ""
            raise AgentSessionCheckpointError(f"manager-selected agent continuation has an invalid public envelope{detail}")
        if code == 8:
            detail = f" ({field})" if field else ""
            raise AgentSessionCheckpointError(f"manager-selected agent continuation contains an invalid runtime snapshot{detail}")
        if code == 9:
            raise AgentSessionCheckpointError(f"runtime snapshot identity does not match coroutine {field}")
        if code != 0:
            raise AgentSessionCheckpointError("manager-selected agent continuation cannot be authenticated")
        try:
            value = json.loads(private)
        except ValueError as exc:
            raise AgentSessionCheckpointError("native role checkpoint receipt is invalid") from exc
        if not isinstance(value, dict):
            raise AgentSessionCheckpointError("native role checkpoint receipt is invalid")
        return value
