"""Native service-name/contract owner with opaque Python extension bindings."""
from __future__ import annotations

from collections.abc import Iterator, Mapping
from enum import IntEnum
from threading import RLock
from typing import Protocol, TypeVar, cast

from pal.foundation.native_contracts import bind_native_factory

from pal.shared.ports import PortContractError, PortKey, PortRegistry, ServiceRef

T = TypeVar("T")
Binding = tuple[str, int]
Lookup = tuple[int, int, int]
Change = tuple[str, int, int]
Receipt = tuple[int, tuple[Change, ...]]


class PortCode(IntEnum):
    OK = 0
    INVALID = 1
    CONFLICT = 2
    FOREIGN_OWNER = 3


class _Owner(Protocol):
    def declare(self, value: Binding) -> Lookup: ...
    def publish(self, values: tuple[Binding, ...]) -> Receipt: ...
    def withdraw(self, values: tuple[Binding, ...]) -> Receipt: ...
    def lookup(self, name: str) -> Lookup: ...
    def read(self) -> tuple[int, tuple[Binding, ...]]: ...


class _Module(Protocol):
    PORT_ROSTER_ENABLED: int
    def PortRoster(self, version: int) -> _Owner: ...


class NativePortRegistry(PortRegistry):
    """Native owns ordered names, contract identity and publication receipts.

    Validation and ServiceRef are language-boundary operations. The adapter
    serializes exact receipt/payload binding only; it never keeps another
    authoritative name-to-service map.
    """

    def __init__(self, module: object, initial: Mapping[str, object] | None = None) -> None:
        native = cast(_Module, module)
        factory = bind_native_factory(lambda: ((native.PORT_ROSTER_ENABLED,), native.PortRoster),
                                      (1,), "native port roster contract unavailable")
        self._owner = factory(1)
        self._payloads: dict[int, object] = {}
        self._contract_payloads: dict[int, PortKey[object]] = {}
        self._references: dict[str, ServiceRef[object]] = {}
        self._lock = RLock()
        self._next_token = 1
        if initial:
            self.publish(initial)

    @staticmethod
    def _check(code: int) -> None:
        if code != PortCode.OK:
            raise RuntimeError(f"native port roster refused: {PortCode(code).name.lower()}")

    def _allocate(self) -> int:
        if self._next_token >= 2**64:
            raise RuntimeError("native port binding identity exhausted")
        token = self._next_token
        self._next_token += 1
        return token

    def _lookup(self, name: str) -> tuple[int, int]:
        code, contract, payload = self._owner.lookup(name)
        self._check(code)
        if (contract and contract not in self._contract_payloads) or (payload and payload not in self._payloads):
            raise RuntimeError("native port roster omitted its exact binding")
        return contract, payload

    def declare(self, key: PortKey[object]) -> None:
        with self._lock:
            old, payload = self._lookup(key.name)
            same = bool(old and self._contract_payloads[old].contract is key.contract)
            conflict = bool(old and not same)
            if not conflict and payload:
                key.validate(self._payloads[payload])
            token = old if same else self._allocate()
            if not same:
                self._contract_payloads[token] = key
            try:
                code, bound, published = self._owner.declare((key.name, token))
            except BaseException as primary:
                if not same:
                    try:
                        actual, _ = self._lookup(key.name)
                        if actual != token:
                            self._contract_payloads.pop(token)
                    except BaseException as cleanup:
                        primary.add_note(f"native port declaration reconciliation failed: {cleanup}")
                raise
            if code != PortCode.OK:
                if not same:
                    self._contract_payloads.pop(token)
                if code == PortCode.CONFLICT:
                    raise PortContractError(f"{key.name}: conflicting contract declaration")
                self._check(code)
            if conflict or bound != token or published != payload:
                raise RuntimeError("invalid native port declaration receipt")
            self._contract_payloads[token] = key

    def validate(self, name: str, value: object) -> None:
        with self._lock:
            contract, _ = self._lookup(name)
            if contract:
                self._contract_payloads[contract].validate(value)

    def observe(self, key: PortKey[T]) -> ServiceRef[T]:
        with self._lock:
            self.declare(key)
            ref = self._references.get(key.name)
            if ref is None:
                ref = ServiceRef(key.name, self.get(key.name))
                self._references[key.name] = ref
            return cast(ServiceRef[T], ref)

    def _apply(self, changes: tuple[Change, ...]) -> None:
        for name, previous, current in changes:
            if current and current not in self._payloads:
                raise RuntimeError("native port publication omitted its payload")
            ref = self._references.get(name)
            if ref is not None:
                ref._value = self._payloads[current] if current else None
            if previous and previous != current:
                self._payloads.pop(previous)

    def _reconcile(self, expected: tuple[Change, ...], primary: BaseException) -> None:
        # A converter can fail after an atomic native publication. Prove
        # each observed outcome before releasing any opaque adapter binding.
        for name, before, after in expected:
            try:
                _, actual = self._lookup(name)
                if actual == after:
                    self._apply(((name, before, after),))
                elif actual == before:
                    if after and after != before:
                        self._payloads.pop(after)
                else:
                    raise RuntimeError("port binding changed during receipt reconciliation")
            except BaseException as cleanup:
                primary.add_note(f"native port {name!r} reconciliation failed: {cleanup}")

    def publish(self, values: Mapping[str, object]) -> None:
        with self._lock:
            detached = dict(values)
            for name, value in detached.items():
                self.validate(name, value)
            changes: list[Change] = []
            # Retain every candidate before native publication. No callback
            # lookup can observe a binding that has no adapter payload.
            try:
                for name, value in detached.items():
                    _, previous = self._lookup(name)
                    token = self._allocate()
                    changes.append((name, previous, token))
                    self._payloads[token] = value
            except BaseException:
                for _, _, token in changes:
                    self._payloads.pop(token, None)
                raise
            expected = tuple(changes)
            try:
                code, receipt = self._owner.publish(tuple((name, token) for name, _, token in expected))
            except BaseException as primary:
                self._reconcile(expected, primary)
                raise
            if code != PortCode.OK:
                for _, _, token in expected:
                    self._payloads.pop(token)
                self._check(code)
            if receipt != expected:
                error = RuntimeError("invalid native port publication receipt")
                self._reconcile(expected, error)
                raise error
            self._apply(receipt)

    def withdraw(self, values: Mapping[str, object]) -> None:
        with self._lock:
            batch: list[Binding] = []
            expected: list[Change] = []
            for name, value in values.items():
                _, payload = self._lookup(name)
                exact = payload if payload and self._payloads[payload] is value else 0
                batch.append((name, exact))
                if exact:
                    expected.append((name, exact, 0))
            try:
                code, receipt = self._owner.withdraw(tuple(batch))
            except BaseException as primary:
                self._reconcile(tuple(expected), primary)
                raise
            self._check(code)
            if receipt != tuple(expected):
                error = RuntimeError("invalid native port withdrawal receipt")
                self._reconcile(tuple(expected), error)
                raise error
            self._apply(receipt)

    def require(self, key: PortKey[T]) -> T:
        with self._lock:
            declaration, payload = self._lookup(key.name)
            if not declaration:
                self.declare(key)
                _, payload = self._lookup(key.name)
            elif self._contract_payloads[declaration].contract is not key.contract:
                raise PortContractError(f"{key.name}: conflicting contract lookup")
            if not payload:
                raise KeyError(key.name)
            return cast(T, self._payloads[payload])

    def optional(self, key: PortKey[T]) -> T | None:
        with self._lock:
            _, payload = self._lookup(key.name)
            if not payload:
                self.declare(key)
                return None
            return self.require(key)

    def __getitem__(self, name: str) -> object:
        with self._lock:
            _, payload = self._lookup(name)
            if not payload:
                raise KeyError(name)
            return self._payloads[payload]

    def __delitem__(self, name: str) -> None:
        with self._lock:
            self.withdraw({name: self[name]})

    def __iter__(self) -> Iterator[str]:
        with self._lock:
            code, rows = self._owner.read()
            self._check(code)
            if any(not token or token not in self._payloads for _, token in rows):
                raise RuntimeError("native port roster omitted an inventory binding")
            return iter(tuple(name for name, _ in rows))

    def __len__(self) -> int:
        with self._lock:
            code, rows = self._owner.read()
            self._check(code)
            return len(rows)
