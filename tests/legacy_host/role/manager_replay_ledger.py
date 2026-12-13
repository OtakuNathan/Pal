"""Manager-owned replay proof and request identity data; no provider or tool effects."""
from __future__ import annotations

from collections.abc import Iterable
from enum import IntEnum
from typing import Protocol, cast

from tests.legacy_host.role.llm_proxy import LLMProxyError
from tests.legacy_host.role.manager_replay_proofs import ReplayProofCodec
from pal.llm.ir import LLMMessageIR, ReplayEnvelope
from pal.foundation.native_contracts import bind_native_factory


DEFAULT_RECEIPT_LIMIT = 32768


class _Code(IntEnum):
    OK = 0
    INVALID = 1
    WRONG_THREAD = 2
    DUPLICATE_SEED = 3
    CAPACITY = 4
    MISSING_PROOF = 5
    DUPLICATE_REQUEST = 6
    INVALID_JOIN = 7
    ACTIVE = 8


class _Owner(Protocol):
    def stats(self) -> tuple[int, int, int, int]: ...
    def seeded(self, scope: str) -> tuple[int, bool]: ...
    def seed(self, scope: str, values: tuple[str, ...]) -> int: ...
    def remember(self, scope: str, proof: str) -> int: ...
    def verify(self, scope: str, values: tuple[str, ...]) -> int: ...
    def reserve(self, identity: str, scope: str) -> int: ...
    def join(self, identity: str) -> int: ...
    def retain(self, scopes: tuple[str, ...]) -> int: ...
    def clear(self) -> int: ...


class _Module(Protocol):
    MANAGER_REPLAY_LEDGER_ENABLED: int
    def ManagerReplayLedger(self, version: int, limit: int) -> _Owner: ...


class _PortableOwner:
    """Independent reference of the previous Manager's set/map ledger."""

    def __init__(self, limit: int) -> None:
        self.limit = limit
        self._replay: dict[str, set[str]] = {}
        self._requests: dict[str, str] = {}
        self._seeded: set[str] = set()
        self._active: set[str] = set()
        self._proof_count = 0

    def stats(self) -> tuple[int, int, int, int]:
        return _Code.OK, len(self._requests), len(self._active), self._proof_count

    def seeded(self, scope: str) -> tuple[int, bool]:
        return _Code.OK, scope in self._seeded

    def seed(self, scope: str, values: tuple[str, ...]) -> int:
        if not scope or any(not proof for proof in values):
            return _Code.INVALID
        if scope in self._seeded:
            return _Code.DUPLICATE_SEED
        new = set(values) - self._replay.get(scope, set())
        if self._proof_count + len(new) > self.limit:
            return _Code.CAPACITY
        self._replay.setdefault(scope, set()).update(new)
        self._proof_count += len(new)
        self._seeded.add(scope)
        return _Code.OK

    def remember(self, scope: str, proof: str) -> int:
        if not scope or not proof:
            return _Code.INVALID
        if proof in self._replay.get(scope, set()):
            return _Code.OK
        if self._proof_count >= self.limit:
            return _Code.CAPACITY
        self._replay.setdefault(scope, set()).add(proof)
        self._proof_count += 1
        return _Code.OK

    def verify(self, scope: str, values: tuple[str, ...]) -> int:
        if not scope or any(not proof for proof in values):
            return _Code.INVALID
        return _Code.OK if set(values) <= self._replay.get(scope, set()) else _Code.MISSING_PROOF

    def reserve(self, identity: str, scope: str) -> int:
        if not identity or not scope:
            return _Code.INVALID
        if identity in self._requests:
            return _Code.DUPLICATE_REQUEST
        if len(self._requests) >= self.limit or self._proof_count >= self.limit:
            return _Code.CAPACITY
        self._requests[identity] = scope
        self._active.add(identity)
        return _Code.OK

    def join(self, identity: str) -> int:
        if identity not in self._active:
            return _Code.INVALID_JOIN
        self._active.remove(identity)
        return _Code.OK

    def retain(self, scopes: tuple[str, ...]) -> int:
        if any(not scope for scope in scopes):
            return _Code.INVALID
        retained = set(scopes) | {self._requests[identity] for identity in self._active}
        for scope in tuple(self._replay):
            if scope not in retained:
                self._proof_count -= len(self._replay.pop(scope))
        self._seeded.intersection_update(retained)
        self._requests = {identity: scope for identity, scope in self._requests.items() if scope in retained}
        return _Code.OK

    def clear(self) -> int:
        if self._active:
            return _Code.ACTIVE
        return self.retain(())


def _accept(raw: int, operation: str) -> None:
    code = _Code(raw)
    if code is _Code.OK:
        return
    if code is _Code.DUPLICATE_SEED:
        raise LLMProxyError("semantic checkpoint scope was already seeded")
    if code is _Code.CAPACITY:
        if operation == "reserve":
            raise LLMProxyError("semantic RPC receipt capacity exhausted")
        if operation == "remember":
            raise LLMProxyError("semantic replay receipt capacity exhausted", provider_started=True, kind="local_state")
        raise LLMProxyError("semantic replay receipt capacity exhausted")
    if code is _Code.MISSING_PROOF:
        raise LLMProxyError("semantic replay has no Manager-owned receipt")
    if code is _Code.DUPLICATE_REQUEST:
        raise LLMProxyError("semantic RPC request identity already used", kind="request_replay")
    raise LLMProxyError(f"semantic replay ledger {operation} refused: {code.name.lower()}",
                        kind="local_state", provider_started=operation == "remember")


class ReplayLedger:
    """Typed value facade, bound once to either the native or the explicit oracle owner."""

    def __init__(self, owner: _Owner, proof_codec: ReplayProofCodec) -> None:
        self._owner = owner
        self._proofs = proof_codec
        self.stats()

    @classmethod
    def portable(cls, limit: int = DEFAULT_RECEIPT_LIMIT) -> ReplayLedger:
        if limit < 1:
            raise ValueError("receipt limit must be positive")
        return cls(_PortableOwner(limit), ReplayProofCodec.portable())

    @classmethod
    def native(cls, module: object, limit: int = DEFAULT_RECEIPT_LIMIT) -> ReplayLedger:
        native = cast(_Module, module)
        factory = bind_native_factory(lambda: ((native.MANAGER_REPLAY_LEDGER_ENABLED,), native.ManagerReplayLedger),
                                      (1,), "native Manager replay ledger contract unavailable")
        proofs = ReplayProofCodec.native(module)
        return cls(factory(1, limit), proofs)

    def message_proof(self, message: LLMMessageIR) -> str | None:
        return self._proofs.message(message)

    def ordinary_proof(self, message: LLMMessageIR) -> str | None:
        return self._proofs.ordinary(message)

    def compact_proof(self, replay: ReplayEnvelope) -> str:
        return self._proofs.compact(replay)

    def stats(self) -> tuple[int, int, int]:
        code, requests, active, proofs = self._owner.stats()
        _accept(code, "stats")
        return requests, active, proofs

    def seeded(self, scope: str) -> bool:
        code, value = self._owner.seeded(scope)
        _accept(code, "seeded")
        return value

    def seed(self, scope: str, proofs: Iterable[str]) -> None:
        _accept(self._owner.seed(scope, tuple(proofs)), "seed")

    def remember(self, scope: str, proof: str) -> None:
        _accept(self._owner.remember(scope, proof), "remember")

    def verify(self, scope: str, proofs: Iterable[str]) -> None:
        _accept(self._owner.verify(scope, tuple(proofs)), "verify")

    def reserve(self, identity: str, scope: str) -> None:
        _accept(self._owner.reserve(identity, scope), "reserve")

    def join(self, identity: str) -> None:
        _accept(self._owner.join(identity), "join")

    def retain(self, scopes: Iterable[str]) -> None:
        _accept(self._owner.retain(tuple(scopes)), "retain")

    def clear(self) -> None:
        _accept(self._owner.clear(), "clear")
