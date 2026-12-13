"""Async owner-loop transport for the native resident, not a Python scheduler.

The Portal extension owns FF, the Jacquard reducer and all turn admission. Its
wake descriptor delivers owned effect attempts and lifecycle receipts. Only the
Python service owner runs coroutines; no native worker enters the interpreter.
"""
from __future__ import annotations

import asyncio
from contextvars import ContextVar
from dataclasses import dataclass
import json
import logging
from typing import Any, Callable, Mapping, Protocol, TYPE_CHECKING

from pal.control.runtime_contracts import (
    BackgroundObservation, BackgroundObservationOutcome, BackgroundObservationRun,
)
from pal.foundation.diagnostics import exception_report
from pal.foundation import EventEnvelope
from tests.legacy_host.native_event_owner import NativeEventOwner, OwnerDispatchResult, OwnerEventBatch
from tests.legacy_host.native_control_admission import NativeControlAdmission, NativeControlLease, NativeControlTransport
from tests.legacy_host.native_control_view import Activity, Busy, ControlProbe, ControlStatus, legacy_probe
from tests.legacy_host.native_timers import NativeTimerScheduler, NativeTimerTransport
from pal.core.native_backend import load_native_extension
from tests.legacy_host.native_effect_values import Receipt, effect_receipt, fault_receipt, owner_receipt
from pal.llm.ir import LLMMessageIR, MessageRole
from pal.memory.native_ingress import RegisteredMemberWire, registered_interjection_member
from pal.shared.payloads import extract_text_from_payload
from pal.shared.timers import TimerScopePort

if TYPE_CHECKING:
    from pal.shared.agent_io import ChannelEnvelope
    from pal.core.module_registry import ModuleHandle, ModuleRegistryPort


OwnerResult = OwnerEventBatch | OwnerDispatchResult | None


_LOG = logging.getLogger(__name__)


_OWNER_WORK_CONTEXT: ContextVar[tuple[object, str] | None] = ContextVar("native_owner_work", default=None)


@dataclass(frozen=True)
class NativeLease:
    turn: str
    kind: str
    generation: str

    @classmethod
    def decode(cls, value: Mapping[str, Any]) -> NativeLease:
        return cls(value["turn"], value["kind"], value["generation"])


class NativeBusinessOwner(Protocol):
    async def execute_effect(self, operation: str, args: list[Any]) -> Mapping[str, Any]: ...
    def abandon_generation(self, lease: NativeLease) -> None: ...
    def latch_stop(self, lease: NativeLease) -> None: ...
    def register_background(self, observation: BackgroundObservation) -> int: ...
    def discard_background(self, reference: int) -> bool: ...


class NativeInputFull(RuntimeError):
    """Owner-local input registry has no space; no reference was transferred."""


class NativeTransport(NativeTimerTransport, NativeControlTransport, Protocol):
    def wake_fd(self) -> int: ...
    def post_user(self, message_id: str, text: str, binding: str) -> str: ...
    def post_registered_body(self, reference: str, body: object) -> str: ...
    def post_user_reference_async(self, message_id: str, reference: str) -> str: ...
    def post_registered_body_async(self, reference: str, body: object) -> str: ...
    def post_user_reference(self, message_id: str, reference: str) -> str: ...
    def offer_background(self, turn: str, reference: str) -> str: ...
    def interrupt(self, turn: str, kind: str, generation: str) -> str: ...
    def barrier(self, name: str, enabled: bool) -> str: ...
    def set_serving(self, enabled: bool) -> str: ...
    def snapshot_json(self) -> str: ...
    def admission_revision(self) -> int: ...
    def control_status(self) -> tuple[int, int, bool, bool, int, int]: ...
    def control_probe(self, probe: int) -> bool: ...
    def control_matches(self, reference: str, kind: str) -> bool: ...
    def active_owner(self) -> dict[str, Any] | None: ...
    def snapshot_value(self) -> dict[str, Any]: ...
    def drain_json(self) -> str: ...
    def drain_values(self) -> list[dict[str, Any]]: ...
    def complete(self, attempt: str, terminal_json: str) -> bool: ...
    def complete_effect_value(self, attempt: str, value: Receipt) -> bool: ...
    def notify_sources(self) -> bool: ...
    def post_owner_event(self, reference: str, kind: str) -> str: ...
    def complete_owner_work(self, attempt: str, terminal_json: str) -> bool: ...
    def complete_owner_value(self, attempt: str, value: Receipt) -> bool: ...
    def request_stop(self) -> None: ...
    def join_json(self) -> str: ...


@dataclass
class _Effect:
    attempt: str
    operation: str
    args: list[Any]
    owner: NativeLease
    task: asyncio.Task[Mapping[str, Any]] | None = None
    started: bool = False
    cancel_requested: bool = False


@dataclass
class _Offer:
    reference: int
    admission: asyncio.Future[BackgroundObservationRun | None]
    completion: asyncio.Future[BackgroundObservationOutcome]
    release_module: Callable[[], None]
    owner: NativeLease | None = None
    stop_requested: bool = False


def _fault(kind: str, extent: str, diagnostic: str) -> dict[str, str]:
    return {"status": "fault", "kind": kind, "extent": extent, "diagnostic": diagnostic}


class NativeResidentBridge:
    """One owner-loop adapter borrowing the real Python effect owner until join."""

    def __init__(self, owner: NativeBusinessOwner, *, queued_users: int = 64,
                 queued_events: int = 128, module_registry: ModuleRegistryPort | None = None,
                 on_changed: Callable[[], None] | None = None,
                 record_diagnostic: Callable[[str, dict[str, str]], None] | None = None,
                 event_owner: NativeEventOwner | None = None,
                 transient: bool = False,
                 transport: NativeTransport | None = None) -> None:
        self.loop = asyncio.get_running_loop()
        self.owner = owner
        self.module_registry = module_registry
        self.on_changed = on_changed
        self._view_listeners: set[Callable[[], None]] = set()
        self._pin_body: Callable[[str, RegisteredMemberWire], tuple[object, bool]] | None = None
        self._registered_opening = False
        self._registered_user_input = False
        self._async_user_admission = False
        self._user_admissions: dict[str, asyncio.Future[str]] = {}
        self._typed_control = False
        self._typed_view = False
        self._typed_effects = False
        self._typed_notices = False
        self._typed_owner = False
        if transport is None:
            module = load_native_extension()
            from tests.legacy_host.native_foreground import current_foreground
            foreground = current_foreground.get() if event_owner is not None and not transient else None
            transport = (foreground.open(module, queued_users, queued_events) if foreground is not None
                         else module.LiveSession(queued_users, queued_events, event_owner is not None, not transient))
            # Select the declared ABI before any work is transferred.
            declarations = module.__dict__
            if declarations.get("REGISTERED_INTERJECTION_BODY_ENABLED", 0) == 1:
                self._pin_body = module.pin_interjection_body
            self._registered_opening = declarations.get("HISTORY_REGISTERED_OPENING_ENABLED", 0) == 1
            self._registered_user_input = declarations.get("REGISTERED_USER_INPUT_ENABLED", 0) == 1
            self._async_user_admission = declarations.get("USER_ASYNC_ADMISSION_ENABLED", 0) == 1
            self._typed_control = declarations.get("RESIDENT_CONTROL_FACTS_ENABLED", 0) == 1
            self._typed_view = declarations.get("RESIDENT_VIEW_ENABLED", 0) == 1
            self._typed_effects = declarations.get("EFFECT_VALUES_ENABLED", 0) == 1
            self._typed_notices = declarations.get("NOTICE_VALUES_ENABLED", 0) == 1
            self._typed_owner = declarations.get("OWNER_VALUES_ENABLED", 0) == 1

        self.transport = transport
        self.event_owner = event_owner
        self.timers = NativeTimerScheduler(transport, self.loop, record_diagnostic, native_dispatch=event_owner is not None)
        self._owner_task: asyncio.Task[OwnerResult] | None = None
        self._owner_attempt: str = "0"
        self.controls = NativeControlAdmission(transport, self.loop, self._current_owner_attempt)
        self._effects: dict[str, _Effect] = {}
        self._offers: dict[str, _Offer] = {}
        self._pending_stops: set[NativeLease] = set()
        self._closing = False
        self._stopped: asyncio.Future[None] = self.loop.create_future()
        self._close_task: asyncio.Task[dict[str, Any]] | None = None
        self._fd = self.transport.wake_fd()
        self.loop.add_reader(self._fd, self._on_ready)

    def view_change_key(self) -> int | dict[str, Any]:
        if self._typed_view:
            return self.transport.admission_revision()
        return self.snapshot()

    def snapshot(self) -> dict[str, Any]:
        value = self.transport.snapshot_value() if self._typed_view else json.loads(self.transport.snapshot_json())
        if not isinstance(value, dict):
            raise ValueError("native snapshot is not an object")
        return value

    def control_status(self) -> ControlStatus:
        if self._typed_control:
            active, queued, quiescing, maintenance, activity, busy = self.transport.control_status()
            return ControlStatus(active, queued, quiescing, maintenance, Activity(activity), Busy(busy))
        return ControlStatus.from_legacy(self.snapshot())

    def control_probe(self, probe: ControlProbe) -> bool:
        if self._typed_control:
            return self.transport.control_probe(int(probe))
        return legacy_probe(self.snapshot(), probe)

    def control_matches(self, lease: NativeControlLease) -> bool:
        if self._typed_control:
            return self.transport.control_matches(lease.reference, lease.kind)
        return bool(self.snapshot()["control_hold"] == {"reference": lease.reference, "kind": lease.kind})

    def active_owner(self) -> NativeLease | None:
        owner = self.transport.active_owner() if self._typed_control else self.snapshot()["owner"]
        return NativeLease.decode(owner) if owner is not None else None

    def subscribe_view(self, listener: Callable[[], None]) -> Callable[[], None]:
        self._view_listeners.add(listener)
        return lambda: self._view_listeners.discard(listener)

    def pin_user_body(self, envelope: ChannelEnvelope) -> tuple[object, bool] | None:
        message = envelope.event.payload
        if self._pin_body is not None and isinstance(message, LLMMessageIR) and message.role == MessageRole.USER and message.parts:
            return self._pin_body(envelope.event.event_id, registered_interjection_member(
                message, envelope.event.created_at, include_kind=self._registered_opening))
        return None

    def post_registered_user(self, envelope: ChannelEnvelope, reference: str, body: object | None = None) -> str:
        event = envelope.event
        if body is not None:
            return self.transport.post_registered_body(reference, body)
        if self._registered_user_input:
            return self.transport.post_user_reference(event.event_id, reference)
        return self.transport.post_user(event.event_id, extract_text_from_payload(event.payload), reference)

    async def post_registered_user_async(self, envelope: ChannelEnvelope, reference: str, body: object | None = None) -> str:
        if not self._async_user_admission:
            return self.post_registered_user(envelope, reference, body)
        if reference in self._user_admissions:
            raise RuntimeError("duplicate native user admission receipt identity")
        future: asyncio.Future[str] = self.loop.create_future()
        self._user_admissions[reference] = future
        try:
            submitted = (self.transport.post_registered_body_async(reference, body) if body is not None
                         else self.transport.post_user_reference_async(envelope.event.event_id, reference))
        except BaseException:
            del self._user_admissions[reference]
            raise
        if submitted != "queued":
            del self._user_admissions[reference]
            return submitted
        # A transferred admission must settle before its caller can release
        # the registered route. Preserve cancellation for the next suspension.
        cancelled = False
        while True:
            try:
                outcome = await asyncio.shield(future)
                break
            except asyncio.CancelledError:
                cancelled = True
        if cancelled:
            task = asyncio.current_task()
            if task is not None:
                task.cancel()
        return outcome

    def post_user(self, message_id: str, text: str, binding: str) -> str:
        return self.transport.post_user(message_id, text, binding)

    def notify_sources(self) -> bool:
        return self.transport.notify_sources()

    def post_event(self, event: EventEnvelope | ChannelEnvelope) -> str:
        if self.event_owner is None:
            raise RuntimeError("native owner work is not enabled")
        reference = self.event_owner.register_event(event)
        try:
            result = self.transport.post_owner_event(reference.reference, reference.kind)
        except BaseException:
            self.event_owner.discard(reference.reference)
            raise
        if result != "queued":
            self.event_owner.discard(reference.reference)
        return result

    def barrier(self, name: str, enabled: bool) -> str:
        return self.transport.barrier(name, enabled)

    def set_serving(self, enabled: bool) -> str:
        return self.transport.set_serving(enabled)

    def open_timer_scope(self) -> TimerScopePort:
        return self.timers.open_scope()

    def interrupt(self, owner: NativeLease) -> str:
        return self.transport.interrupt(owner.turn, owner.kind, owner.generation)

    def _request_stop(self, offer: _Offer) -> None:
        offer.stop_requested = True
        if offer.owner is None or offer.completion.done():
            return
        if self.interrupt(offer.owner) == "full":
            # Completion/view wakeups are the retry trigger, not a polling loop.
            self._pending_stops.add(offer.owner)

    def _retry_stops(self) -> None:
        for owner in tuple(self._pending_stops):
            if self.interrupt(owner) != "full":
                self._pending_stops.discard(owner)

    async def offer_background_observation(self, observation: BackgroundObservation, *,
                                           owner: ModuleHandle | None = None) -> BackgroundObservationRun | None:
        if self._closing:
            return None
        release_module: Callable[[], None] = lambda: None
        if owner is not None:
            if self.module_registry is None or not self.module_registry.is_current(owner):
                return None
            ownership = owner.background_work.acquire()
            if ownership is None:
                return None
            release_module = ownership.close
        try:
            reference = self.owner.register_background(observation)
        except NativeInputFull:
            release_module()
            return None
        except BaseException:
            release_module()
            raise
        key = str(reference)
        offer = _Offer(reference, self.loop.create_future(), self.loop.create_future(), release_module)
        if key in self._offers:
            release_module()
            raise RuntimeError("business owner reused a live observation identity")
        self._offers[key] = offer
        try:
            result = self.transport.offer_background(observation.event.event_id, key)
        except BaseException:
            self._release_offer(key)
            raise
        if result != "queued":
            self._release_offer(key)
            return None
        try:
            return await asyncio.shield(offer.admission)
        except asyncio.CancelledError:
            # The transfer is already native-owned. Keep the reference and module
            # generation until refusal or actual joined teardown, even with no
            # remaining caller awaiting the admission receipt.
            self._request_stop(offer)
            raise

    def _release_offer(self, key: str) -> None:
        offer = self._offers.pop(key)
        if offer.owner is not None:
            self._pending_stops.discard(offer.owner)
        try:
            self.owner.discard_background(offer.reference)
        except Exception as error:
            self.loop.call_exception_handler({"message": "native input reference cleanup failed", "exception": error})
        finally:
            try:
                offer.release_module()
            except Exception as error:
                self.loop.call_exception_handler({"message": "native module lease cleanup failed", "exception": error})

    def _background_receipt(self, notice: Mapping[str, Any]) -> None:
        key = notice["reference"]
        offer = self._offers[key]
        status = notice["status"]
        if status == "refused":
            self._release_offer(key)
            offer.admission.set_result(None)
        elif status == "admitted":
            if offer.owner is not None:
                raise RuntimeError("duplicate native background admission")
            offer.owner = NativeLease.decode(notice["owner"])
            offer.admission.set_result(BackgroundObservationRun(offer.completion, lambda: self._request_stop(offer)))
            if offer.stop_requested:
                self._request_stop(offer)
        elif status == "ended":
            if offer.owner != NativeLease.decode(notice["owner"]):
                raise RuntimeError("native background teardown does not match admission")
            close = notice["close"]
            result = notice["exit"]
            outcome = BackgroundObservationOutcome(
                "failed" if result == "aborted" or (close is not None and close["memory"] != "closed") else result,
                json.dumps(close) if close is not None and close["memory"] != "closed" else None,
            )
            self._release_offer(key)
            if not offer.completion.done():
                offer.completion.set_result(outcome)
        else:
            raise RuntimeError(f"unknown native background receipt {status!r}")

    def _start_effect(self, notice: Mapping[str, Any]) -> None:
        effect = _Effect(notice["attempt"], notice["operation"], notice["args"], NativeLease.decode(notice["owner"]))
        if self._effects:
            raise RuntimeError("resident submitted an effect before the preceding terminal")
        self._effects[effect.attempt] = effect

        async def run() -> Mapping[str, Any]:
            effect.started = True
            return await self.owner.execute_effect(effect.operation, effect.args)

        effect.task = self.loop.create_task(run(), name=f"native.{effect.operation}:{effect.attempt}")
        effect.task.add_done_callback(lambda task: self._effect_done(effect, task))

    def _cancel_generation(self, notice: Mapping[str, Any]) -> None:
        owner = NativeLease.decode(notice["owner"])
        for effect in self._effects.values():
            if effect.owner == owner and str(effect.args[2]) == notice["sequence"]:
                effect.cancel_requested = True
                assert effect.task is not None
                effect.task.cancel()
                return
        # A draft terminal may already have crossed; abandon only this lease.
        try:
            self.owner.abandon_generation(owner)
        except Exception as error:
            self.loop.call_exception_handler({"message": "native generation abandonment failed", "exception": error})

    def _effect_done(self, effect: _Effect, task: asyncio.Task[Mapping[str, Any]]) -> None:
        try:
            if task.cancelled():
                terminal: Mapping[str, Any] = _fault("cancelled", "uncertain" if effect.started else "not_applied",
                    "owner coroutine cancelled before its terminal")
            else:
                try:
                    terminal = task.result()
                except Exception as error:
                    report = exception_report(error)
                    _LOG.error("Native effect %s failed: %s", effect.operation, report)
                    terminal = _fault("transport", "uncertain", report)
            if effect.cancel_requested:
                try:
                    self.owner.abandon_generation(effect.owner)
                except Exception as error:
                    terminal = _fault("transport", "uncertain", exception_report(error))
            if self._typed_effects:
                try:
                    value = effect_receipt(effect.operation, terminal)
                except (TypeError, ValueError, KeyError) as error:
                    value = fault_receipt("schema", "uncertain", exception_report(error))
                # The native terminal algebra validates this value against the
                # pending operation before publishing the exact FF receipt.
                del self._effects[effect.attempt]
                accepted = self.transport.complete_effect_value(effect.attempt, value)
            else:
                try:
                    encoded = json.dumps(terminal, ensure_ascii=True, allow_nan=False)
                except (TypeError, ValueError) as error:
                    encoded = json.dumps(_fault("schema", "uncertain", exception_report(error)))
                del self._effects[effect.attempt]
                accepted = self.transport.complete(effect.attempt, encoded)
            if not accepted:
                raise RuntimeError("native resident rejected its unique effect terminal")
        except Exception as error:
            self.loop.call_exception_handler({"message": "native effect terminal failed", "exception": error})
            raise

    @staticmethod
    def _batch(batch: OwnerEventBatch) -> dict[str, Any]:
        return {"events": [{"reference": event.reference, "kind": event.kind} for event in batch.events],
                "more": batch.more, "unscanned_users_possible": batch.unscanned_users_possible}

    def _start_owner_work(self, notice: Mapping[str, Any]) -> None:
        owner = self.event_owner
        if owner is None or self._owner_task is not None:
            raise RuntimeError("unexpected overlapping native owner work")
        operation, attempt = notice["operation"], notice["attempt"]
        self._owner_attempt = attempt

        async def run() -> OwnerResult:
            token = _OWNER_WORK_CONTEXT.set((self, attempt))
            try:
                if operation == "scan_sources":
                    return owner.scan(notice["capacity"])
                if operation == "dispatch_event":
                    return await owner.dispatch(notice["reference"], notice["capacity"])
                if operation == "timer_callback":
                    await self.timers.run_native_callback(notice["reference"])
                    return None
                raise ValueError(f"unknown native owner operation {operation!r}")
            finally:
                _OWNER_WORK_CONTEXT.reset(token)

        self._owner_task = self.loop.create_task(run(), name=f"native.owner.{operation}:{attempt}")
        self._owner_task.add_done_callback(lambda task: self._owner_done(attempt, operation, task))

    def _owner_done(self, attempt: str, operation: str, task: asyncio.Task[OwnerResult]) -> None:
        if self._owner_task is not task:
            raise RuntimeError("native owner task identity mismatch")
        self._owner_task = None
        self._owner_attempt = "0"
        if self._typed_owner:
            try:
                result = task.result()
            except (Exception, asyncio.CancelledError) as error:
                value = fault_receipt("transport", "uncertain", exception_report(error))
            else:
                try:
                    value = owner_receipt(operation, result)
                except (TypeError, ValueError) as error:
                    value = fault_receipt("schema", "uncertain", exception_report(error))
            accepted = self.transport.complete_owner_value(attempt, value)
        else:
            try:
                result = task.result()
                if isinstance(result, OwnerEventBatch):
                    terminal = {"status": "ok", **self._batch(result)}
                elif isinstance(result, OwnerDispatchResult):
                    terminal = {"status": "ok", "disposition": result.disposition, "derived": self._batch(result.derived)}
                elif result is None and operation == "timer_callback":
                    terminal = {"status": "ok"}
                else:
                    raise ValueError("invalid owner work result")
                encoded = json.dumps(terminal, ensure_ascii=True, allow_nan=False)
            except (Exception, asyncio.CancelledError) as error:
                encoded = json.dumps(_fault("transport", "uncertain", exception_report(error)))
            accepted = self.transport.complete_owner_work(attempt, encoded)
        if not accepted:
            raise RuntimeError("native resident rejected its unique owner work terminal")

    def _current_owner_attempt(self) -> str:
        context = _OWNER_WORK_CONTEXT.get()
        return context[1] if context is not None and context[0] is self and context[1] == self._owner_attempt else "0"

    def _on_ready(self) -> None:
        notices = self.transport.drain_values() if self._typed_notices else json.loads(self.transport.drain_json())
        for notice in notices:
            kind = notice["type"]
            if kind == "effect":
                self._start_effect(notice)
            elif kind == "cancel":
                self._cancel_generation(notice)
            elif kind == "stop_latched":
                self.owner.latch_stop(NativeLease.decode(notice["owner"]))
            elif kind == "background":
                self._background_receipt(notice)
            elif kind == "timer":
                self.timers.receive(notice["reference"], notice["status"])
            elif kind == "user_admission":
                future = self._user_admissions.pop(notice["reference"], None)
                if future is None or future.done():
                    raise RuntimeError("unexpected native user admission receipt")
                status = notice["status"]
                if status not in {"queued", "full", "closed", "invalid", "duplicate"}:
                    future.set_exception(RuntimeError(f"invalid native user admission outcome: {status!r}"))
                else:
                    future.set_result(status)
            elif kind == "owner_work":
                self._start_owner_work(notice)
            elif kind == "discard_owner_event":
                if self.event_owner is None:
                    raise RuntimeError("unexpected native event discard")
                self.event_owner.discard(notice["reference"])
            elif kind == "discard_timer_callback":
                self.timers.discard_native_callback(notice["reference"])
            elif kind in {"control_claim", "control_release"}:
                self.controls.receive(notice)
            elif kind == "changed":
                self._retry_stops()
                for listener in tuple(self._view_listeners):
                    try:
                        listener()
                    except Exception as error:
                        self.loop.call_exception_handler({"message": "native view listener failed", "exception": error})
                if self.on_changed is not None:
                    try:
                        self.on_changed()
                    except Exception as error:
                        self.loop.call_exception_handler({"message": "native view observer failed", "exception": error})
            elif kind == "stopped":
                if (self._effects or self._offers or self.timers.pending_receipts or self._owner_task is not None
                        or self.controls.pending or self._user_admissions):
                    raise RuntimeError("native stop delivered before owner receipts settled")
                self._stopped.set_result(None)
            else:
                raise RuntimeError(f"unknown native owner notification {kind!r}")

    async def close(self) -> dict[str, Any]:
        if self.timers.is_callback_task() or self._current_owner_attempt() != "0":
            raise RuntimeError("owner callback cannot await its own resident join")
        if self._close_task is None:
            self.request_stop()
            self._close_task = self.loop.create_task(self._join(), name="native.resident.join")
        return await asyncio.shield(self._close_task)

    def request_stop(self) -> None:
        if not self._closing:
            self._closing = True
            self.timers.close()
            self.transport.request_stop()

    async def _join(self) -> dict[str, Any]:
        await self._stopped
        try:
            await self.timers.join()
            await self.controls.join()
            value = json.loads(self.transport.join_json())
            if not isinstance(value, dict):
                raise ValueError("native join receipt is not an object")
            return value
        finally:
            self.loop.remove_reader(self._fd)
            if self.event_owner is not None:
                self.event_owner.release_unadmitted()
