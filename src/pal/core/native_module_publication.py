"""Native publication transaction with existing synchronous extension observers."""
from __future__ import annotations

from enum import IntEnum
from threading import RLock
from typing import Protocol, cast

from pal.foundation.native_contracts import bind_native_factory

from pal.core.module_publication import ModulePublicationObserver
from pal.core.module_registry import ModuleHandle


class Command(IntEnum):
    PUBLISH = 0
    WITHDRAW = 1
    SUBSCRIBE = 2
    UNSUBSCRIBE = 3


class Code(IntEnum):
    OK = 0
    INVALID = 1
    BUSY = 2
    STALE = 3
    EXHAUSTED = 4
    FOREIGN_OWNER = 5
    PUBLICATION_FOREIGN = 6
    PUBLICATION_PENDING = 7
    OBSERVER_FOREIGN = 8
    DUPLICATE_OBSERVER = 9
    CALLBACK_FAILED = 10


class PlanKind(IntEnum):
    TERMINAL = 0
    RETRY = 1
    APPLY = 2
    CLEANUP = 3


class EffectKind(IntEnum):
    PUBLISH = 0
    WITHDRAW = 1


Effect = tuple[int, int, int]
Step = tuple[int, int, tuple[Effect, ...]]
Plan = tuple[int, int, int, tuple[Step, ...]]
StepReceipt = tuple[int, int, bool]
View = tuple[int, tuple[tuple[str, int, int], ...], tuple[tuple[str, int, int], ...],
             tuple[str, ...], tuple[str, ...], tuple[int, ...]]


class _Owner(Protocol):
    def begin(self, request: tuple[int, str, int, int]) -> Plan: ...
    def settle(self, receipt: tuple[int, tuple[StepReceipt, ...]]) -> Plan: ...
    def read(self) -> View: ...


class _Module(Protocol):
    MODULE_PUBLICATION_ENABLED: int
    def ModulePublication(self, version: int) -> _Owner: ...


def _combine(errors: list[BaseException]) -> BaseException:
    primary = next((error for error in errors if not isinstance(error, Exception)), errors[0])
    for error in errors:
        if error is not primary:
            primary.add_note(f"Additional projection cleanup failure: {type(error).__name__}: {error}")
    return primary


class NativeModulePublications:
    """Native owns committed membership, transaction progress and compensation.

    The language adapter retains opaque observer/handle/admission values.
    It executes only the exact synchronous callback effects in a native
    plan, reports the attempted prefix and successful steps, and propagates
    the original exceptions. Reentrant mutation is explicitly refused by the
    native owner; committed read views remain available during a callback.
    """

    def __init__(self, module: object) -> None:
        native = cast(_Module, module)
        factory = bind_native_factory(lambda: ((native.MODULE_PUBLICATION_ENABLED,), native.ModulePublication),
                                      (1,), "native module publication contract unavailable")
        self._owner = factory(1)
        self._objects: dict[int, object] = {}
        self._identities: dict[int, int] = {}
        self._next_token = 1
        self._lock = RLock()

    def _intern(self, value: object) -> int:
        identity = id(value)
        token = self._identities.get(identity)
        if token is not None:
            if self._objects[token] is not value:
                raise RuntimeError("native publication adapter identity collision")
            return token
        if self._next_token >= 2**64:
            raise RuntimeError("native publication adapter identity exhausted")
        token = self._next_token
        self._next_token += 1
        self._objects[token] = value
        try:
            self._identities[identity] = token
        except BaseException:
            self._objects.pop(token)
            raise
        return token

    def _view(self) -> View:
        value = self._owner.read()
        code = Code(value[0])
        if code is not Code.OK:
            raise RuntimeError(f"native module publication view refused: {code.name.lower()}")
        return value

    def _prune(self) -> None:
        retained = set(self._view()[5])
        if not retained.issubset(self._objects):
            raise RuntimeError("native publication omitted its retained adapter binding")
        for token in tuple(self._objects):
            if token not in retained:
                value = self._objects.pop(token)
                self._identities.pop(id(value))

    @property
    def handles(self) -> dict[str, ModuleHandle]:
        with self._lock:
            return {name: cast(ModuleHandle, self._objects[handle]) for name, handle, _ in self._view()[1]}

    @property
    def observers(self) -> dict[str, tuple[ModuleHandle, ModulePublicationObserver]]:
        with self._lock:
            return {name: (cast(ModuleHandle, self._objects[owner]), cast(ModulePublicationObserver, self._objects[observer]))
                    for name, owner, observer in self._view()[2]}

    @staticmethod
    def _refusal(code: Code, name: str) -> BaseException:
        if code is Code.PUBLICATION_FOREIGN:
            return RuntimeError(f"Module projection cleanup belongs to another generation: {name}")
        if code is Code.PUBLICATION_PENDING:
            return RuntimeError(f"Module projection cleanup remains pending: {name}")
        if code is Code.OBSERVER_FOREIGN:
            return RuntimeError(f"Module observer cleanup belongs to another generation: {name}")
        if code is Code.DUPLICATE_OBSERVER:
            return ValueError(f"Module publication observer already registered: {name}")
        return RuntimeError(f"native module publication refused: {code.name.lower()} ({name})")

    def _bind_plan(self, kind: PlanKind, ticket: int, steps: tuple[Step, ...]
                   ) -> tuple[tuple[int, tuple[tuple[EffectKind, ModulePublicationObserver, ModuleHandle], ...]], ...]:
        if not ticket or not steps or len({step[0] for step in steps}) != len(steps):
            raise RuntimeError("invalid native publication plan identity")
        result = []
        for identity, owner, effects in steps:
            if (not identity or owner not in self._objects or not 1 <= len(effects) <= 2
                    or (kind is PlanKind.APPLY and len(effects) != 1)):
                raise RuntimeError("invalid native publication plan step")
            bound = tuple((EffectKind(effect), cast(ModulePublicationObserver, self._objects[observer]),
                           cast(ModuleHandle, self._objects[handle])) for effect, observer, handle in effects)
            if len(bound) == 2 and (bound[0][0], bound[1][0]) != (EffectKind.WITHDRAW, EffectKind.PUBLISH):
                raise RuntimeError("invalid native projection compensation order")
            result.append((identity, bound))
        return tuple(result)

    def _execute_plan(self, kind: PlanKind, ticket: int, steps: tuple[Step, ...]
                      ) -> tuple[tuple[StepReceipt, ...], list[BaseException]]:
        # Bind the entire plan before the first callback. An absent token
        # cannot leave an unrecorded partially performed plan.
        bound = self._bind_plan(kind, ticket, steps)
        receipts: list[StepReceipt] = []
        errors: list[BaseException] = []
        for identity, effects in bound:
            completed = 0
            failed = False
            for effect, observer, handle in effects:
                try:
                    if effect is EffectKind.PUBLISH:
                        observer.published(handle)
                    else:
                        observer.withdrawn(handle)
                except BaseException as error:
                    errors.append(error)
                    failed = True
                    break
                completed += 1
            receipts.append((identity, completed, failed))
            if failed and kind is PlanKind.APPLY:
                break
        return tuple(receipts), errors

    def _drive(self, command: Command, handle: ModuleHandle, extra: object | None) -> None:
        token = self._intern(handle)
        extra_token = self._intern(extra) if extra is not None else 0
        primary: BaseException | None = None
        plan = self._owner.begin((int(command), handle.module_id, token, extra_token))
        while True:
            raw_code, raw_kind, ticket, steps = plan
            code, kind = Code(raw_code), PlanKind(raw_kind)
            if kind is PlanKind.TERMINAL:
                if ticket or steps:
                    raise RuntimeError("native publication terminal retained a callback plan")
                if primary is not None:
                    if code is not Code.CALLBACK_FAILED:
                        primary.add_note(f"Unexpected native publication settlement: {code.name.lower()}")
                    raise primary
                if code is not Code.OK:
                    raise self._refusal(code, handle.module_id)
                return
            if code is not Code.OK:
                raise self._refusal(code, handle.module_id)
            receipts, errors = self._execute_plan(kind, ticket, steps)
            if errors:
                if kind is PlanKind.CLEANUP and primary is not None:
                    cleanup = _combine(errors)
                    subject = "observer" if command is Command.SUBSCRIBE else "projection"
                    primary.add_note(f"Module {subject} cleanup remains pending: {type(cleanup).__name__}: {cleanup}")
                else:
                    primary = _combine(errors)
            try:
                plan = self._owner.settle((ticket, receipts))
            except BaseException as boundary:
                if primary is not None:
                    primary.add_note(f"Native publication receipt unavailable: {type(boundary).__name__}: {boundary}")
                    raise primary from boundary
                raise

    def _operate(self, command: Command, handle: ModuleHandle, extra: object | None = None) -> None:
        with self._lock:
            try:
                self._drive(command, handle, extra)
            except BaseException as primary:
                try:
                    self._prune()
                except BaseException as cleanup:
                    primary.add_note(f"Native publication binding reconciliation failed: {type(cleanup).__name__}: {cleanup}")
                raise
            else:
                self._prune()

    def publish(self, handle: ModuleHandle) -> None:
        admission = handle.mounted_subtree.admission if handle.mounted_subtree is not None else handle
        self._operate(Command.PUBLISH, handle, admission)

    def withdraw(self, handle: ModuleHandle) -> None:
        self._operate(Command.WITHDRAW, handle)

    def subscribe(self, owner: ModuleHandle, observer: ModulePublicationObserver) -> None:
        self._operate(Command.SUBSCRIBE, owner, observer)

    def unsubscribe(self, owner: ModuleHandle) -> None:
        self._operate(Command.UNSUBSCRIBE, owner)
