"""Pending controls own independent expiry events, never a main-loop scan."""
from __future__ import annotations

from collections.abc import Awaitable, Callable
from datetime import datetime, timezone

from pal.control.contracts import ControlDelivery
from pal.core.contracts import PendingControlRequest
from tests.legacy_host.resident_state import ControlScopeState
from pal.shared.timers import TimerHandlePort, TimerScopePort


class ControlRequests:
    def __init__(self, scopes: dict[str, ControlScopeState], timers: TimerScopePort,
                 deliver: Callable[[ControlDelivery], Awaitable[bool]]) -> None:
        self._scopes = scopes
        self._timers = timers
        self._deliver = deliver
        self._expirations: dict[tuple[str, str], TimerHandlePort] = {}

    def get(self, scope: str, kind: str) -> PendingControlRequest | None:
        state = self._scopes.get(scope)
        return state.pending_requests.get(kind) if state is not None else None

    def put(self, request: PendingControlRequest) -> None:
        self.remove(request.control_scope_key, request.request_kind)
        if not request.executing:
            key = (request.control_scope_key, request.request_kind)

            async def expire() -> None:
                await self.expire(request)

            self._expirations[key] = self._timers.schedule(
                (request.expires_at - datetime.now(timezone.utc)).total_seconds(), expire)
        # A refused timer admission cannot publish a request that never expires.
        state = self._scopes.setdefault(request.control_scope_key, ControlScopeState())
        state.pending_requests[request.request_kind] = request

    def remove(self, scope: str, kind: str) -> PendingControlRequest | None:
        timer = self._expirations.pop((scope, kind), None)
        if timer is not None:
            timer.cancel()
        state = self._scopes.get(scope)
        return state.pending_requests.pop(kind, None) if state is not None else None

    def is_current(self, request: PendingControlRequest) -> bool:
        return self.get(request.control_scope_key, request.request_kind) is request

    def set_executing(self, request: PendingControlRequest, executing: bool) -> None:
        if self.is_current(request):
            request.executing = executing
            self.put(request)

    def model_state(self, request: PendingControlRequest) -> tuple[str, bool] | None:
        if not self.is_current(request):
            return None
        return str(request.payload["stage"]), bool(request.payload.get("compact_confirmed"))

    def confirm_model(self, request: PendingControlRequest) -> bool:
        if self.model_state(request) is None:
            return False
        request.payload.update(stage="think", compact_confirmed=True)
        return True

    def begin_model(self, request: PendingControlRequest) -> bool:
        if self.model_state(request) is None:
            return False
        request.payload["stage"] = "executing"
        self.set_executing(request, True)
        return True

    def require_model_compact(self, request: PendingControlRequest) -> bool:
        if self.model_state(request) is None:
            return False
        request.payload["stage"] = "confirm"
        self.set_executing(request, False)
        return True

    async def expire(self, request: PendingControlRequest) -> None:
        if self.is_current(request) and not request.executing:
            self.remove(request.control_scope_key, request.request_kind)
            if request.expired_delivery is not None:
                await self._deliver(request.expired_delivery)

    def invalidate_context(self) -> None:
        for scope in self._scopes.values():
            for request in tuple(scope.pending_requests.values()):
                if request.context_sensitive:
                    self.remove(request.control_scope_key, request.request_kind)

    def close(self) -> None:
        self._timers.close()
        self._expirations.clear()
