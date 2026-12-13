"""Native administrative lifecycle directory and exact maintenance receipts."""
from __future__ import annotations

from enum import IntEnum
import logging
from threading import RLock
from typing import TYPE_CHECKING, Protocol, cast

from pal.foundation.native_contracts import bind_native_factory

from pal.core.lifecycle_owner import ModuleLifecycleOwner, ModuleLifecycleOwnerResult
from pal.shared import RuntimeStatus

if TYPE_CHECKING:
    from pal.core.main_context import MainContext

LOGGER = logging.getLogger(__name__)


class Code(IntEnum):
    OK = 0
    INVALID = 1
    BUSY = 2
    STALE = 3
    EXHAUSTED = 4
    FOREIGN_OWNER = 5


class Action(IntEnum):
    DETACH = 0
    REATTACH = 1


OwnerRow = tuple[str, int]
BoundOwner = tuple[str, int, ModuleLifecycleOwner]
Route = tuple[int, int, bool, tuple[OwnerRow, ...]]
Match = tuple[int, bool]
Call = tuple[int, int, int, str]
View = tuple[int, tuple[OwnerRow, ...], tuple[tuple[str, str], ...], tuple[str, ...], tuple[int, ...]]


class _Directory(Protocol):
    def register_owner(self, value: OwnerRow) -> int: ...
    def bind(self, value: tuple[str, str]) -> int: ...
    def resolve(self, name: str) -> Route: ...
    def begin(self, value: tuple[int, str, str]) -> Route: ...
    def select(self, value: tuple[int, tuple[Match, ...]]) -> Call: ...
    def settle(self, value: tuple[int, int, str, str, str]) -> int: ...
    def abandon(self, ticket: int) -> int: ...
    def read(self) -> View: ...


class _Module(Protocol):
    MODULE_LIFECYCLE_DIRECTORY_ENABLED: int
    def ModuleLifecycleDirectory(self, version: int) -> _Directory: ...


class NativeLifecycleDirectory:
    """Native owns owner names/order, bindings and administrative settlement.

    Python retains the existing lifecycle callback objects by opaque token.
    The native directory snapshots the ordered owner candidates and validates
    the exact lookup prefix and result before changing detached status.
    """

    def __init__(self, module: object) -> None:
        native = cast(_Module, module)
        factory = bind_native_factory(lambda: ((native.MODULE_LIFECYCLE_DIRECTORY_ENABLED,), native.ModuleLifecycleDirectory),
                                      (1,), "native module lifecycle directory unavailable")
        self._owner = factory(1)
        self._payloads: dict[int, ModuleLifecycleOwner] = {}
        self._next_token = 1
        self._lock = RLock()

    @staticmethod
    def _check(code: int) -> None:
        if code != Code.OK:
            raise RuntimeError(f"native module lifecycle refused: {Code(code).name.lower()}")

    def _read(self) -> View:
        view = self._owner.read()
        self._check(view[0])
        return view

    def _prune(self) -> None:
        retained = set(self._read()[4])
        if not retained.issubset(self._payloads):
            raise RuntimeError("native lifecycle directory omitted its owner binding")
        for token in tuple(self._payloads):
            if token not in retained:
                self._payloads.pop(token)

    @property
    def owners(self) -> dict[str, ModuleLifecycleOwner]:
        with self._lock:
            return {name: self._payloads[token] for name, token in self._read()[1]}

    @property
    def module_owners(self) -> dict[str, str]:
        with self._lock:
            return dict(self._read()[2])

    def detached_modules(self) -> tuple[str, ...]:
        with self._lock:
            return self._read()[3]

    def register_owner(self, owner: ModuleLifecycleOwner, *, owner_id: str | None = None) -> None:
        resolved = str(owner_id or owner.owner_id or "").strip()
        if not resolved:
            raise ValueError("lifecycle owner_id is required")
        with self._lock:
            if self._next_token >= 2**64:
                raise RuntimeError("native lifecycle owner binding identity exhausted")
            token = self._next_token
            self._next_token += 1
            self._payloads[token] = owner
            try:
                self._check(self._owner.register_owner((resolved, token)))
            except BaseException as primary:
                try:
                    self._prune()
                except BaseException as cleanup:
                    primary.add_note(f"native lifecycle owner reconciliation failed: {cleanup}")
                raise
            self._prune()

    def bind_module(self, module_id: str, owner_id: str) -> None:
        module = str(module_id or "").strip()
        owner = str(owner_id or "").strip()
        if module and owner:
            with self._lock:
                self._check(self._owner.bind((module, owner)))

    def _bind_rows(self, rows: tuple[OwnerRow, ...]) -> tuple[BoundOwner, ...]:
        return tuple((name, token, self._payloads[token]) for name, token in rows)

    @staticmethod
    def _matches(normalized: str, direct: bool, bound: tuple[BoundOwner, ...]
                 ) -> tuple[tuple[Match, ...], ModuleLifecycleOwner | None]:
        if direct:
            if len(bound) != 1:
                raise RuntimeError("invalid native direct lifecycle route")
            return (), bound[0][2]
        matches = []
        for _, token, owner in bound:
            try:
                matched = bool(owner.owns_module(normalized))
            except Exception as error:
                # Preserve the existing discovery fallback without silently
                # presenting a refused membership check as a successful one.
                LOGGER.warning("module lifecycle membership check refused (%s)", type(error).__name__)
                matched = False
            matches.append((token, matched))
            if matched:
                return tuple(matches), owner
        return tuple(matches), None

    def resolve(self, module_id: str) -> ModuleLifecycleOwner | None:
        normalized = str(module_id or "").strip()
        with self._lock:
            code, ticket, direct, rows = self._owner.resolve(normalized)
            self._check(code)
            if ticket:
                raise RuntimeError("native lifecycle read unexpectedly acquired an operation")
            bound = self._bind_rows(rows)
        return self._matches(normalized, direct, bound)[1]

    def perform(self, module_id: str, action: Action) -> str | None:
        normalized = str(module_id or "").strip()
        ticket = 0
        try:
            with self._lock:
                code, ticket, direct, rows = self._owner.begin((int(action), module_id, normalized))
                self._check(code)
                if not ticket:
                    raise RuntimeError("native lifecycle omitted its operation ticket")
                bound = self._bind_rows(rows)
            # A native operation retains the exact callback candidates.
            # Never hold the adapter lock across any extension callback.
            matches, observed = self._matches(normalized, direct, bound)
            with self._lock:
                code, call_ticket, owner_token, registered_id = self._owner.select((ticket, matches))
                self._check(code)
                if not owner_token:
                    if call_ticket or registered_id or observed is not None:
                        raise RuntimeError("invalid native lifecycle no-owner receipt")
                    ticket = 0
                elif call_ticket != ticket or self._payloads.get(owner_token) is not observed or observed is None:
                    raise RuntimeError("invalid native lifecycle selected owner receipt")
            if not owner_token:
                result_status = None
            else:
                assert observed is not None
                if action is Action.DETACH:
                    result = observed.detach_module(module_id)
                else:
                    reloader = getattr(observed, "reload_module", None)
                    result = reloader(module_id) if callable(reloader) else observed.attach_module(module_id)
                if (not isinstance(result, ModuleLifecycleOwnerResult) or result.module_id != module_id
                        or result.owner_id not in (registered_id, observed.owner_id)):
                    raise RuntimeError("module lifecycle callback returned a foreign receipt")
                with self._lock:
                    self._check(self._owner.settle((ticket, owner_token, result.module_id, registered_id, str(result.status))))
                    ticket = 0
                result_status = result.status
        except BaseException as primary:
            with self._lock:
                if ticket:
                    try:
                        code = self._owner.abandon(ticket)
                        if code not in (Code.OK, Code.STALE):
                            self._check(code)
                    except BaseException as cleanup:
                        primary.add_note(f"native lifecycle abandonment refused: {cleanup}")
                try:
                    self._prune()
                except BaseException as cleanup:
                    primary.add_note(f"native lifecycle binding reconciliation failed: {cleanup}")
            raise
        with self._lock:
            self._prune()
        return result_status


class NativeModuleLifecycle:
    """Administrative adapter. Capability and extension implementations remain unchanged."""

    def __init__(self, context: MainContext, directory: NativeLifecycleDirectory) -> None:
        self.context = context
        self.directory = directory

    def publish_module_capabilities(self, module_id: str) -> list[str]:
        return self.context.publish_module_capabilities(self.context.module_registry.require(module_id))

    def withdraw_module_capabilities(self, module_id: str) -> list[str]:
        handle = self.context.module_registry.get(module_id)
        return self.context.withdraw_module_capabilities(handle) if handle is not None else []

    def _perform(self, module_id: str, action: Action) -> str:
        result = self.directory.perform(module_id, action)
        if result is not None:
            return result
        self.context.module_registry.require(module_id)
        return RuntimeStatus.FORBIDDEN

    def detach_module(self, module_id: str) -> str:
        return self._perform(module_id, Action.DETACH)

    def reattach_module(self, module_id: str) -> str:
        return self._perform(module_id, Action.REATTACH)
