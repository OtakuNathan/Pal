"""Selected Manager-side native checkpoint validation; no role execution or replay policy."""
from __future__ import annotations

import json
from pathlib import Path
from typing import Any, Mapping, Protocol, cast

from pal.bunshin.checkpoint import AgentSessionCheckpointError
from pal.foundation.native_contracts import bind_native_factory


class _Owner(Protocol):
    def admit_public(self, envelope: str) -> tuple[int, str, str]: ...
    def authenticate(self, root: str, envelope: str) -> tuple[int, str, str]: ...


class _Module(Protocol):
    ROLE_CHECKPOINT_AUTH_ENABLED: int
    def RoleCheckpointAuthentication(self, version: int) -> _Owner: ...


class NativeRoleCheckpointOpener:
    def __init__(self, module: object) -> None:
        native = cast(_Module, module)
        factory = bind_native_factory(
            lambda: ((native.ROLE_CHECKPOINT_AUTH_ENABLED,), native.RoleCheckpointAuthentication),
            (3,), "native role checkpoint authentication unavailable",
        )
        self._owner = factory(3)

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

    def decode(self, raw: str) -> dict[str, Any]:
        # Verify original stored lexemes before JSON can collapse duplicate
        # members or coerce a number. Only the admitted detached DTO returns.
        self._admit_public(raw)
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
