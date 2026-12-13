"""One FF-owned local settings store for a selected role; host reads only."""
from __future__ import annotations

from collections.abc import Iterator, Mapping
from contextlib import contextmanager
from contextvars import ContextVar
from enum import IntEnum
from pathlib import Path
from typing import Callable, Protocol, cast

from pal.foundation.native_contracts import bind_native_factory
from pal.llm.native_settings import EffortDeclaration, EffortSelection, NativeSettingsError, SettingsCode, SettingsExtent
from pal.llm.native_usage import UsageCommand, UsageReceipt
from pal.llm.portable_settings import PortableSettingsSnapshots
from pal.llm.repository import ACTIVE_LLM_ENDPOINT_SETTING_KEY, _think_level_setting_key


class _Operation(IntEnum):
    INITIALIZE = 0
    GET = 1
    SET = 2
    ERASE = 3
    REFRESH = 4
    BEGIN = 5
    COMMIT = 6
    ROLLBACK = 7


_Seed = tuple[tuple[str, str | None], ...]
_Command = tuple[int, int, str, str | None, _Seed]
_Receipt = tuple[int, int, str | None, int, bool]


class _Owner(Protocol):
    def status(self) -> _Receipt: ...
    def apply(self, command: _Command) -> _Receipt: ...
    def apply_usage(self, command: UsageCommand) -> UsageReceipt: ...
    def resolve_efforts(self, value: tuple[int, bool, tuple[EffortDeclaration, ...]]) -> tuple[int, int, tuple[EffortSelection, ...]]: ...
    def close(self) -> None: ...


class _Module(Protocol):
    ROLE_SETTINGS_ENABLED: int
    ROLE_USAGE_LEDGER_ENABLED: int
    ROLE_LOCAL_EFFORT_ENABLED: int
    def RoleSettings(self, version: int, path: str) -> _Owner: ...


def bind_role_settings(module: object) -> Callable[[int, str], _Owner]:
    native = cast(_Module, module)
    return bind_native_factory(lambda: ((native.ROLE_SETTINGS_ENABLED, native.ROLE_USAGE_LEDGER_ENABLED, native.ROLE_LOCAL_EFFORT_ENABLED), native.RoleSettings),
                               (1, 1, 1), "native role local settings contract unavailable")


def _check(receipt: _Receipt) -> tuple[str | None, int, bool]:
    code, sqlite, value, ticket, existed = receipt
    status = SettingsCode(code)
    if status is not SettingsCode.OK:
        raise NativeSettingsError(status, sqlite, 0, SettingsExtent.NOT_APPLIED)
    return value, ticket, existed


class NativeRoleSettingsSnapshot(PortableSettingsSnapshots):
    owns_usage_ledger = True

    def __init__(self, factory: Callable[[int, str], _Owner], database: Path, values: Mapping[str, str | None]) -> None:
        self._owner = factory(1, str(database))
        self._ticket: ContextVar[int] = ContextVar("native_role_settings_ticket", default=0)
        try:
            _check(self._owner.status())
            _check(self._owner.apply((int(_Operation.INITIALIZE), 0, "", None, tuple(values.items()))))
        except BaseException:
            self._owner.close()
            raise

    def close(self) -> None:
        self._owner.close()

    def apply_usage(self, value: UsageCommand) -> UsageReceipt:
        return self._owner.apply_usage(value)

    def resolve_model_effort_batch(self, entries: tuple[EffortDeclaration, ...], *,
                                   persist: bool) -> tuple[EffortSelection, ...]:
        raw, sqlite, decisions = self._owner.resolve_efforts((self._ticket.get(), persist, entries))
        code = SettingsCode(raw)
        if code is not SettingsCode.OK:
            raise NativeSettingsError(code, sqlite, 0, SettingsExtent.NOT_APPLIED)
        if (len(decisions) > len(entries) or any(item[0] not in {0, 1} for item in decisions)
                or any(item[0] != 0 for item in decisions[:-1])
                or len(decisions) < len(entries) and (not decisions or decisions[-1][0] == 0)):
            raise NativeSettingsError(SettingsCode.INVALID, sqlite, 0, SettingsExtent.NOT_APPLIED)
        return decisions

    def _apply(self, operation: _Operation, key: str = "", value: str | None = None) -> tuple[str | None, int, bool]:
        return _check(self._owner.apply((int(operation), self._ticket.get(), key, value, ())))

    @contextmanager
    def selection_transaction(self) -> Iterator[None]:
        _, ticket, _ = self._apply(_Operation.BEGIN)
        if not ticket:
            raise RuntimeError("native role settings omitted transaction ticket")
        token = self._ticket.set(ticket)
        try:
            try:
                yield
                self._apply(_Operation.COMMIT)
            except BaseException as original:
                try:
                    self._apply(_Operation.ROLLBACK)
                except BaseException as cleanup:
                    original.add_note(f"native role settings rollback refused: {cleanup}")
                raise
        finally:
            self._ticket.reset(token)

    def refresh(self) -> None:
        self._apply(_Operation.REFRESH)

    def get(self, setting_key: str) -> str | None:
        return self._apply(_Operation.GET, setting_key)[0]

    def set(self, setting_key: str, setting_value: str) -> str:
        value = str(setting_value)
        seen, _, _ = self._apply(_Operation.SET, str(setting_key), value)
        if seen != value:
            raise RuntimeError("native role settings mutation receipt mismatch")
        return value

    def delete(self, setting_key: str) -> bool:
        return self._apply(_Operation.ERASE, str(setting_key))[2]

    def get_think_level(self, endpoint_id: str) -> str | None:
        return self.get(_think_level_setting_key(endpoint_id))

    def set_think_level(self, endpoint_id: str, think_level: str) -> str:
        normalized = str(think_level or "").strip()
        if not normalized:
            raise ValueError("think_level must be non-empty")
        return self.set(_think_level_setting_key(endpoint_id), normalized)

    def get_active_llm_endpoint_id(self) -> str | None:
        value = str(self.get(ACTIVE_LLM_ENDPOINT_SETTING_KEY) or "").strip()
        return value or None

    def set_active_llm_endpoint_id(self, endpoint_id: str) -> str:
        return self.set(ACTIVE_LLM_ENDPOINT_SETTING_KEY, str(endpoint_id).strip())
