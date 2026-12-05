"""Native pending-control owner with local delivery payload and timer adapters."""
from __future__ import annotations

from collections.abc import Awaitable, Callable
from dataclasses import dataclass
from datetime import datetime, timezone
from enum import IntEnum
from typing import Protocol, cast

from pal.control.contracts import ControlDelivery
from pal.core.contracts import PendingControlRequest
from pal.shared.timers import TimerHandlePort, TimerScopePort


class _Code(IntEnum):
    OK = 0
    MISSING = 1
    STALE = 2
    INVALID = 3
    BUSY = 4
    NOT_DUE = 5
    EXPIRED = 6


class _Stage(IntEnum):
    ABSENT = 0
    WAITING = 1
    CONFIRM = 2
    THINK = 3
    EXECUTING = 4


class _Event(IntEnum):
    CONFIRM = 0
    BEGIN = 1
    PAUSE = 2
    NEED_COMPACT = 3
    REMOVE = 4
    EXPIRE = 5
    RENEW = 6


_Receipt = tuple[int, int, int, int, bool]


class _PendingPort(Protocol):
    def publish(self, value: tuple[str, str, str, int, bool, int]) -> _Receipt: ...
    def lookup(self, value: tuple[str, str]) -> _Receipt: ...
    def transition(self, value: tuple[str, str, str, int, int, int]) -> _Receipt: ...
    def invalidate(self, closing: bool) -> tuple[int, tuple[int, ...]]: ...


class _ModulePort(Protocol):
    PENDING_CONTROL_ENABLED: int

    def PendingControlOwner(self, version: int) -> _PendingPort: ...


@dataclass(slots=True)
class _Payload:
    request: PendingControlRequest
    timer: TimerHandlePort | None


def _clock(when: datetime) -> int:
    return max(1, int(when.timestamp() * 1_000_000))


class NativeControlRequests:
    def __init__(self, module: object, timers: TimerScopePort,
                 deliver: Callable[[ControlDelivery], Awaitable[bool]]) -> None:
        port = cast(_ModulePort, module)
        if port.PENDING_CONTROL_ENABLED != 1:
            raise RuntimeError("native pending-control owner unavailable")
        self._owner = port.PendingControlOwner(1)
        self._timers = timers
        self._deliver = deliver
        self._payloads: dict[int, _Payload] = {}

    @property
    def scope_count(self) -> int:
        return len({item.request.control_scope_key for item in self._payloads.values()})

    @staticmethod
    def _key(request: PendingControlRequest) -> tuple[str, str]:
        return request.control_scope_key, request.request_kind

    @staticmethod
    def _require(receipt: _Receipt) -> _Receipt:
        if receipt[0] != _Code.OK:
            raise RuntimeError(f"native pending-control transition refused (code={receipt[0]})")
        return receipt

    def _lookup(self, scope: str, kind: str) -> tuple[_Receipt, _Payload] | None:
        receipt = self._owner.lookup((scope, kind))
        if receipt[0] == _Code.MISSING:
            return None
        self._require(receipt)
        payload = self._payloads.get(receipt[1])
        if payload is None:
            raise RuntimeError("native pending-control receipt has no payload")
        payload.request.executing = receipt[3] == _Stage.EXECUTING
        return receipt, payload

    def _exact(self, request: PendingControlRequest) -> tuple[_Receipt, _Payload] | None:
        current = self._lookup(*self._key(request))
        return current if current is not None and current[1].request is request else None

    def _transition(self, request: PendingControlRequest, token: int, event: _Event, time: int = 0) -> _Receipt:
        return self._owner.transition((*self._key(request), request.request_id, token, int(event),
                                       time if time else _clock(datetime.now(timezone.utc))))

    def _arm(self, request: PendingControlRequest) -> TimerHandlePort:
        handle: TimerHandlePort | None = None

        async def expire() -> None:
            current = self._exact(request)
            if current is not None and current[1].timer is handle:
                await self.expire(request)

        handle = self._timers.schedule((request.expires_at - datetime.now(timezone.utc)).total_seconds(), expire)
        return handle

    @staticmethod
    def _replace_timer(payload: _Payload, timer: TimerHandlePort | None) -> None:
        old, payload.timer = payload.timer, timer
        if old is not None:
            old.cancel()

    def _drop(self, token: int) -> PendingControlRequest:
        payload = self._payloads.pop(token)
        self._replace_timer(payload, None)
        return payload.request

    def get(self, scope: str, kind: str) -> PendingControlRequest | None:
        current = self._lookup(scope, kind)
        return current[1].request if current is not None else None

    def put(self, request: PendingControlRequest) -> None:
        current = self._exact(request)
        if current is not None:
            receipt, payload = current
            timer = None if receipt[3] == _Stage.EXECUTING else self._arm(request)
            try:
                self._require(self._transition(request, receipt[1], _Event.RENEW, _clock(request.expires_at)))
            except BaseException:
                if timer is not None:
                    timer.cancel()
                raise
            self._replace_timer(payload, timer)
            return
        stage = _Stage.WAITING
        if request.request_kind == "model_switch":
            raw_stage = request.payload.get("stage")
            if raw_stage not in {"confirm", "think"}:
                raise ValueError("invalid initial model draft stage")
            stage = _Stage.CONFIRM if raw_stage == "confirm" else _Stage.THINK
        if request.executing:
            raise ValueError("pending-control publication cannot start executing")
        timer = self._arm(request)
        try:
            receipt = self._require(self._owner.publish((*self._key(request), request.request_id,
                _clock(request.expires_at), request.context_sensitive, int(stage))))
        except BaseException:
            timer.cancel()
            raise
        if receipt[2]:
            self._drop(receipt[2])
        self._payloads[receipt[1]] = _Payload(request, timer)

    def remove(self, scope: str, kind: str) -> PendingControlRequest | None:
        current = self._lookup(scope, kind)
        if current is None:
            return None
        receipt, payload = current
        removed = self._require(self._transition(payload.request, receipt[1], _Event.REMOVE))
        return self._drop(removed[2])

    def is_current(self, request: PendingControlRequest) -> bool:
        return self._exact(request) is not None

    def _advance(self, request: PendingControlRequest, event: _Event, *, rearm: bool = False) -> bool:
        current = self._exact(request)
        if current is None:
            return False
        receipt, payload = current
        timer = self._arm(request) if rearm else None
        try:
            updated = self._transition(request, receipt[1], event,
                                       _clock(request.expires_at) if rearm else 0)
            if updated[0] == _Code.EXPIRED:
                if timer is not None:
                    timer.cancel()
                return False
            self._require(updated)
        except BaseException:
            if timer is not None:
                timer.cancel()
            raise
        if rearm or updated[3] == _Stage.EXECUTING:
            self._replace_timer(payload, timer)
        request.executing = updated[3] == _Stage.EXECUTING
        return True

    def set_executing(self, request: PendingControlRequest, executing: bool) -> None:
        current = self._exact(request)
        if current is None or request.executing == executing:
            return
        self._advance(request, _Event.BEGIN if executing else _Event.PAUSE, rearm=not executing)

    def model_state(self, request: PendingControlRequest) -> tuple[str, bool] | None:
        current = self._exact(request)
        if current is None:
            return None
        receipt = current[0]
        return _Stage(receipt[3]).name.lower(), receipt[4]

    def confirm_model(self, request: PendingControlRequest) -> bool:
        return self._advance(request, _Event.CONFIRM)

    def begin_model(self, request: PendingControlRequest) -> bool:
        return self._advance(request, _Event.BEGIN)

    def require_model_compact(self, request: PendingControlRequest) -> bool:
        return self._advance(request, _Event.NEED_COMPACT, rearm=True)

    async def expire(self, request: PendingControlRequest) -> None:
        current = self._exact(request)
        if current is None:
            return
        receipt, payload = current
        expired = self._transition(request, receipt[1], _Event.EXPIRE, _clock(datetime.now(timezone.utc)))
        if expired[0] == _Code.BUSY:
            return
        if expired[0] == _Code.NOT_DUE:
            self._replace_timer(payload, self._arm(request))
            return
        self._require(expired)
        retired = self._drop(expired[2])
        if retired.expired_delivery is not None:
            await self._deliver(retired.expired_delivery)

    def invalidate_context(self) -> None:
        self._invalidate(False)

    def _invalidate(self, closing: bool) -> None:
        code, tokens = self._owner.invalidate(closing)
        if code != _Code.OK:
            raise RuntimeError(f"native pending-control retirement refused (code={code})")
        for token in tokens:
            self._drop(token)

    def close(self) -> None:
        self._invalidate(True)
        self._timers.close()
