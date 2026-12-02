"""Owner-local Portal compatibility for the typed C++ L1 record table."""
from __future__ import annotations

import json
from enum import IntEnum
from typing import Callable, Protocol, cast
from weakref import WeakValueDictionary

from pal.llm.ir import LLMMessageIR, NativeHistoryBatch, NativeHistoryFacts
from pal.llm.serde import message_from_payload, message_to_payload
from pal.memory.turn_ir import L1TurnIR, L1TurnState
from pal.memory.turn_storage import L1TurnProtocolError, TurnChange, TurnReservation, TurnTableFactory
from pal.shared.json_values import thaw_json
from pal.shared.result_snapshot import ResultSnapshotRef
from pal.memory.persistence.contracts import HistoryCursor, NativeHistoryCapture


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
    UNSUPPORTED = 11


class NativeTurnTableError(L1TurnProtocolError):
    def __init__(self, operation: str, code: TableCode, diagnostic: str) -> None:
        super().__init__(f"native L1 {operation} refused: {code.name.lower()}: {diagnostic}")
        self.code = code
        self.operation = operation


class NativeTableBinding(Protocol):
    def project_settled(self, turn_id: str, token: int) -> tuple[int, str, int, int, tuple[str, ...], object | None]: ...
    def project_settled_with_facts(self, turn_id: str, token: int) -> tuple[int, str, int, int, tuple[str, ...], object | None,
        tuple[bool, bool, bool, bool, tuple[tuple[str, str, str], ...]]]: ...
    def checkpoint(self, prior: HistoryCursor) -> tuple[int, str, int, tuple[tuple[str, int], ...], bytes, str]: ...
    def index(self) -> tuple[int, str, tuple[tuple[str, int], ...]]: ...
    def lookup(self, turn_id: str) -> tuple[int, str, int]: ...
    def read(self, turn_id: str, token: int) -> tuple[int, str, str]: ...
    def open_round(self, turn_id: str) -> tuple[int, str, int]: ...
    def read_base(self, turn_id: str, token: int) -> tuple[int, str, str]: ...
    def read_round(self, turn_id: str, token: int) -> tuple[int, str, tuple[int, int, int, str, str] | None]: ...
    def stream_assistant(self, turn_id: str, payload: str) -> tuple[int, str, int]: ...
    def prepare(self, kind: int, payloads: tuple[str, ...]) -> tuple[int, str, int, tuple[int, ...]]: ...
    def publish(self, ticket: int) -> tuple[int, str]: ...
    def abort(self, ticket: int) -> tuple[int, str]: ...


class NativeTableModule(Protocol):
    HISTORY_PAYLOAD_ENABLED: int
    HISTORY_ROUND_ENABLED: int
    HISTORY_PROJECTION_FACTS_ENABLED: int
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

    def __init__(self, constructor: Callable[[int], NativeTableBinding], *, projection_facts: bool = False) -> None:
        self._native = constructor(0)
        self._projection_facts = projection_facts
        self._views: WeakValueDictionary[int, L1TurnIR] = WeakValueDictionary()
        self._round_views: WeakValueDictionary[int, L1TurnIR] = WeakValueDictionary()
        self._message_views: WeakValueDictionary[int, LLMMessageIR] = WeakValueDictionary()

    def native_projection_batch(self, turn: L1TurnIR) -> NativeHistoryBatch | None:
        code, diagnostic, token = self._native.lookup(turn.turn_id)
        if code == TableCode.MISSING:
            return None
        _check("projection lookup", code, diagnostic)
        # The selected compatibility view must be the exact view the
        # table issued for this token. A same-revision reconstruction
        # or a stale replacement cannot claim native provenance.
        if self._views.get(token) is not turn:
            return None
        facts = None
        if self._projection_facts:
            code, diagnostic, table, returned_token, ids, handle, value = self._native.project_settled_with_facts(turn.turn_id, token)
            facts = NativeHistoryFacts(*value)
        else:
            code, diagnostic, table, returned_token, ids, handle = self._native.project_settled(turn.turn_id, token)
        if code == TableCode.UNSUPPORTED:
            return None
        _check("project settled", code, diagnostic)
        if token != returned_token or handle is None:
            raise L1TurnProtocolError("native projection receipt changed its source token")
        return NativeHistoryBatch(table, token, ids, handle, facts)

    def checkpoint_native(self, prior: HistoryCursor) -> NativeHistoryCapture:
        code, diagnostic, table, keys, payload, raw_refs = self._native.checkpoint(prior)
        _check("checkpoint", code, diagnostic)
        # Only detached reference metadata crosses to the existing result
        # snapshot owner. The changed turn bytes are opaque to Python.
        references: dict[str, ResultSnapshotRef] = {}
        for item in json.loads(raw_refs):
            ref = ResultSnapshotRef.from_dict(item)
            references[ref.snapshot_id] = ref
        return NativeHistoryCapture((table, keys), payload, tuple(references.values()))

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
            code, diagnostic, draft = self._native.read_round(turn_id, token)
            _check("read_round", code, diagnostic)
            if draft is None:
                code, diagnostic, payload = self._native.read(turn_id, token)
                _check("read", code, diagnostic)
                view = _decode(payload)
            else:
                base_token, revision, prefix_count, _, payload = draft
                old_view = self._round_views.get(base_token)
                if old_view is not None:
                    prefix = old_view.messages[:-1]
                    metadata, state = old_view.metadata, old_view.state
                else:
                    base = self._views.get(base_token)
                    if base is None:
                        code, diagnostic, base_payload = self._native.read_base(turn_id, base_token)
                        _check("read_base", code, diagnostic)
                        base = _decode(base_payload)
                        self._views[base_token] = base
                    prefix = base.messages[:prefix_count]
                    metadata, state = base.metadata, base.state
                message = self._draft_message(token, payload)
                view = L1TurnIR(turn_id, (*prefix, message), state, revision, metadata)
                self._round_views[base_token] = view
            self._views[token] = view
        return view

    def _draft_message(self, token: int, payload: str) -> LLMMessageIR:
        message = self._message_views.get(token)
        if message is None:
            message = message_from_payload(json.loads(payload))
            self._message_views[token] = message
        return message

    def stream_assistant(self, turn_id: str, message: LLMMessageIR) -> None:
        payload = json.dumps(message_to_payload(message), separators=(",", ":"), allow_nan=False)
        if message_from_payload(json.loads(payload)) != message:
            raise L1TurnProtocolError("stream message is not a lossless canonical IR value")
        code, diagnostic, token = self._native.stream_assistant(turn_id, payload)
        _check("stream_assistant", code, diagnostic)
        if token <= 0:
            raise L1TurnProtocolError("invalid native stream token")
        self._message_views[token] = message

    def has_open_round(self, turn_id: str) -> bool:
        code, diagnostic, token = self._native.open_round(turn_id)
        if code == TableCode.MISSING:
            return False
        _check("open_round", code, diagnostic)
        return token > 0

    def message(self, turn_id: str, message_id: str) -> LLMMessageIR | None:
        code, diagnostic, token = self._native.open_round(turn_id)
        if code == TableCode.MISSING:
            return None
        _check("open_round", code, diagnostic)
        if token:
            code, diagnostic, draft = self._native.read_round(turn_id, token)
            _check("read_round", code, diagnostic)
            if draft is None:
                raise L1TurnProtocolError("native round receipt missing draft")
            if draft[3] == message_id:
                return self._draft_message(token, draft[4])
        turn = self.get(turn_id)
        return next((m for m in turn.messages if m.message_id == message_id), None) if turn else None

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
        enabled = binding.HISTORY_PAYLOAD_ENABLED == 1 and binding.HISTORY_ROUND_ENABLED == 1
        constructor = binding.HistoryTable
    except AttributeError as exc:
        raise RuntimeError("native L1 pilot requires a payload-enabled native extension with round ownership") from exc
    if enabled != 1 or not callable(constructor):
        raise RuntimeError("native L1 pilot requires a payload-enabled native extension with round ownership")
    try:
        projection_facts = binding.HISTORY_PROJECTION_FACTS_ENABLED == 1
    except AttributeError:
        projection_facts = False  # original ABI-v2 declaration
    return lambda: NativeTurnTable(constructor, projection_facts=projection_facts)
