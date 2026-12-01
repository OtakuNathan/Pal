"""Owner-local Portal compatibility for the typed C++ L1 record table."""
from __future__ import annotations

import json
from enum import IntEnum
from typing import Callable, Protocol, cast
from weakref import WeakValueDictionary

from pal.llm.serde import message_from_payload, message_to_payload
from pal.memory.turn_ir import L1TurnIR, L1TurnState
from pal.memory.turn_storage import L1TurnProtocolError, TurnChange, TurnReservation, TurnTableFactory
from pal.shared.json_values import thaw_json


class TableCode(IntEnum):
    OK = 0
    MISSING = 1
    DUPLICATE = 2
    STALE = 3
    INVALID = 4
    WRONG_OWNER = 5
    EXHAUSTED = 6
    WRONG_TICKET = 7
    SYNTAX = 8
    LIMIT = 9
    SCHEMA = 10


class NativeTurnTableError(L1TurnProtocolError):
    def __init__(self, operation: str, code: TableCode, diagnostic: str) -> None:
        super().__init__(f"native L1 {operation} refused: {code.name.lower()}: {diagnostic}")
        self.code = code
        self.operation = operation


class NativeTableBinding(Protocol):
    def index(self) -> tuple[int, str, tuple[tuple[str, int], ...]]: ...
    def lookup(self, turn_id: str) -> tuple[int, str, int]: ...
    def read(self, turn_id: str, token: int) -> tuple[int, str, str]: ...
    def prepare(self, kind: int, payloads: tuple[str, ...]) -> tuple[int, str, int, tuple[int, ...]]: ...
    def publish(self, ticket: int) -> tuple[int, str]: ...
    def abort(self, ticket: int) -> tuple[int, str]: ...


class NativeTableModule(Protocol):
    HISTORY_PAYLOAD_ENABLED: int
    HistoryTable: Callable[[int], NativeTableBinding]


def _check(operation: str, code: int, diagnostic: str) -> None:
    try:
        status = TableCode(code)
    except ValueError as exc:
        raise L1TurnProtocolError("unknown native L1 status") from exc
    if status is not TableCode.OK:
        raise NativeTurnTableError(operation, status, diagnostic)


def _encode(turn: L1TurnIR) -> str:
    payload = json.dumps({
        "turn_id": turn.turn_id,
        "state": turn.state.value,
        "revision": turn.revision,
        "metadata": thaw_json(turn.metadata),
        "messages": [message_to_payload(message) for message in turn.messages],
    }, separators=(",", ":"), allow_nan=False)
    # The compatibility view must be equal to its authoritative stored
    # value. Do not cache a permissive Python-only representation that the
    # canonical serializer would silently normalize (e.g. sets/map keys).
    if _decode(payload) != turn:
        raise L1TurnProtocolError("L1 turn is not a lossless canonical IR value")
    return payload


def _decode(payload: str) -> L1TurnIR:
    value = json.loads(payload)
    return L1TurnIR(
        turn_id=value["turn_id"], state=L1TurnState(value["state"]),
        revision=value["revision"], metadata=value["metadata"],
        messages=tuple(message_from_payload(m) for m in value["messages"]),
    )


class NativeTurnTable:
    """No owning Python copy of native history; weak views preserve identity
    only while a compatibility caller already holds that immutable record.
    """

    def __init__(self, constructor: Callable[[int], NativeTableBinding]) -> None:
        self._native = constructor(0)
        self._views: WeakValueDictionary[int, L1TurnIR] = WeakValueDictionary()

    def ids(self) -> tuple[str, ...]:
        code, diagnostic, keys = self._native.index()
        _check("index", code, diagnostic)
        return tuple(key for key, _ in keys)

    def get(self, turn_id: str) -> L1TurnIR | None:
        code, diagnostic, token = self._native.lookup(turn_id)
        if code == TableCode.MISSING:
            return None
        _check("lookup", code, diagnostic)
        view = self._views.get(token)
        if view is None:
            code, diagnostic, payload = self._native.read(turn_id, token)
            _check("read", code, diagnostic)
            view = _decode(payload)
            self._views[token] = view
        return view

    def prepare(self, kind: TurnChange, turns: tuple[L1TurnIR, ...]) -> TurnReservation:
        code, diagnostic, ticket, tokens = self._native.prepare(
            int(kind), tuple(_encode(turn) for turn in turns)
        )
        _check("prepare", code, diagnostic)
        if ticket <= 0:
            raise L1TurnProtocolError("invalid native L1 mutation ticket")

        def abort() -> None:
            _check("abort", *self._native.abort(ticket))
            for token in tokens:
                self._views.pop(token, None)

        try:
            if len(tokens) != len(turns) or any(token <= 0 for token in tokens):
                raise L1TurnProtocolError("invalid native L1 mutation receipt")
            # Allocate weak-view bookkeeping before the final business guard.
            # These tokens are not discoverable until the native publish.
            for token, turn in zip(tokens, turns):
                self._views[token] = turn
        except BaseException:
            abort()
            raise

        return TurnReservation(lambda: _check("publish", *self._native.publish(ticket)), abort)


def native_turn_table_factory(module: object) -> TurnTableFactory:
    binding = cast(NativeTableModule, module)
    try:
        enabled = binding.HISTORY_PAYLOAD_ENABLED
        constructor = binding.HistoryTable
    except AttributeError as exc:
        raise RuntimeError("native L1 pilot requires a payload-enabled native extension") from exc
    if enabled != 1 or not callable(constructor):
        raise RuntimeError("native L1 pilot requires a payload-enabled native extension")
    return lambda: NativeTurnTable(constructor)
