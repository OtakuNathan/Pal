"""Provider-local physical lifecycle for the optional Native channel edge.

The C++ hub owns declaration, admission, publication and withdrawal. This
module owns only an explicitly registered provider instance's physical
event loop and normalized queue. No Python core/runtime/turn is assembled.
"""
from __future__ import annotations

import asyncio
from collections.abc import Callable
from dataclasses import dataclass
import logging
from pathlib import Path
import threading
from typing import Protocol

from pal.channel.native_physical_queue import (
    NativeBody, NativeCacheNotice, NativeFrame, NativeInput, NativePhysicalQueue, NativePresentation, NativeReceipt, NativeTaskNotice,
)
from pal.shared.agent_io import ChannelEnvelope, ResponseHandle


logger = logging.getLogger(__name__)
IngressOffer = Callable[[ChannelEnvelope, str, NativeBody], bool]
CommandMenu = tuple[tuple[str, str], ...]


@dataclass(frozen=True, slots=True)
class PhysicalBinding:
    runtime_root: Path
    endpoint: str
    kind: str
    provider: str
    version: str
    ticket: str
    command_menu: CommandMenu = ()


class PhysicalProvider(Protocol):
    """The four effects belong exclusively to the provider's own lane.

    A successful return from render means physical delivery completed, not
    merely accepted into another outbox. No tool or model port is present.
    """

    async def start(self) -> None: ...
    async def render(self, handle: ResponseHandle, frames: tuple[NativeFrame, ...], kind: str) -> None: ...
    async def quiesce(self) -> None: ...
    async def stop(self) -> None: ...


ProviderFactory = Callable[[PhysicalBinding, IngressOffer], PhysicalProvider]
# Ordered exact capability receipt shared by the installed edge and registry.
TaskDestination = tuple[str, str]  # private scope, opaque reply target JSON
QueueOpening = tuple[int, bool, bool, bool, bool, bool, bool, bool, bool, bool, TaskDestination] | int | tuple[int, bool] | tuple[int, bool, bool] | tuple[int, bool, bool, bool] | tuple[int, bool, bool, bool, bool] | tuple[int, bool, bool, bool, bool, bool] | tuple[int, bool, bool, bool, bool, bool, bool] | tuple[int, bool, bool, bool, bool, bool, bool, bool] | tuple[int, bool, bool, bool, bool, bool, bool, bool, bool] | tuple[int, bool, bool, bool, bool, bool, bool, bool, bool, bool]


@dataclass(frozen=True, slots=True)
class PhysicalRegistration:
    provider: str
    version: str
    kinds: tuple[str, ...]
    factory: ProviderFactory
    interactive: bool = False
    sleep_notice: bool = False
    lifecycle_seconds: float | None = None
    model_confirmation: bool = False
    cache_notice: bool = False
    cache_hot_result: bool = False
    reset_confirmation: bool = False
    model_menu: bool = False
    control_panel: bool = False
    task_notice: bool = False
    task_attachment: bool = False
    task_card: bool = False
    task_destination: Callable[[PhysicalProvider], TaskDestination | None] | None = None


class PhysicalProviderRuntime:
    """One language-owned transport instance, retained until its exact join."""

    def __init__(self, binding: PhysicalBinding, factory: ProviderFactory, timeout: float, *, interactive: bool = False, sleep_notice: bool = False,
                 model_confirmation: bool = False, cache_notice: bool = False, cache_hot_result: bool = False, reset_confirmation: bool = False, model_menu: bool = False, control_panel: bool = False,
                 task_notice: bool = False, task_attachment: bool = False, task_card: bool = False,
                 task_destination: Callable[[PhysicalProvider], TaskDestination | None] | None = None) -> None:
        self._task_destination = task_destination
        self.destination: TaskDestination | None = None
        self.binding = binding
        self._factory = factory
        self._timeout = timeout
        self._ready = threading.Event()
        self._stop = threading.Event()
        self._startup_ok = False
        self._cleanup_ok = False
        self._loop: asyncio.AbstractEventLoop | None = None
        self._output_ready: asyncio.Event | None = None
        self._provider: PhysicalProvider | None = None
        self._queue_closed = False
        self._queue_clean = False
        self.queue = NativePhysicalQueue(binding.endpoint, self._notify_output, interactive=interactive, sleep_notice=sleep_notice,
                                         model_confirmation=model_confirmation, cache_notice=cache_notice, cache_hot_result=cache_hot_result, reset_confirmation=reset_confirmation, model_menu=model_menu, control_panel=control_panel, task_notice=task_notice,
                                         task_attachment=task_attachment, task_card=task_card)
        self._worker = threading.Thread(target=self._run, name="pal-physical-provider", daemon=True)
        self._thread_started = False

    def _notify_output(self) -> None:
        loop, event = self._loop, self._output_ready
        if loop is None or event is None:
            raise RuntimeError("physical provider lane is absent")
        loop.call_soon_threadsafe(event.set)

    def open(self) -> int:
        # Only a cold physical setup join. Native steady-state calls never
        # wait on this lane's I/O or invoke the actual render callback.
        try:
            self._worker.start()
            self._thread_started = True
        except RuntimeError as error:
            logger.error("Physical provider thread start failed: %s", type(error).__name__)
            self._cleanup_ok = True
            return -1
        if not self._ready.wait(self._timeout):
            logger.error("Physical provider startup receipt deadline expired")
            self._request_stop()
            return -1
        if not self._startup_ok or not self._worker.is_alive():
            return -1
        return self.queue.wake_fd

    def _request_stop(self) -> None:
        self._stop.set()
        try:
            self._notify_output()
        except RuntimeError:
            # No live loop to wake; the exact thread join below decides
            # whether that was already retired or cleanup remains pending.
            pass

    def _run(self) -> None:
        try:
            asyncio.run(self._serve())
        except BaseException as error:
            logger.error("Physical provider lane failed: %s", type(error).__name__)
            self._cleanup_ok = False
            if self._startup_ok:
                self.queue.provider_failed()
        finally:
            self._loop = None
            self._output_ready = None
            self._ready.set()

    async def _serve(self) -> None:
        self._loop = asyncio.get_running_loop()
        self._output_ready = asyncio.Event()
        clean = True
        try:
            self._provider = self._factory(self.binding, self.queue.offer)
            async with asyncio.timeout(self._timeout):
                await self._provider.start()
            if self._stop.is_set():
                return
            if self._task_destination is not None:
                pair = self._task_destination(self._provider)
                if pair is not None and (type(pair) is not tuple or len(pair) != 2 or any(
                    type(value) is not str or not value or "\x00" in value or len(value.encode()) > 65536 for value in pair
                )):
                    raise ValueError("invalid task destination")
                self.destination = pair
            self._startup_ok = True
            self._ready.set()
            while not self._stop.is_set():
                await self._output_ready.wait()
                self._output_ready.clear()
                for _ in range(8):
                    if self._stop.is_set() or not await self.queue.render_one(self._provider.render):
                        break
                if self.queue.has_output and not self._stop.is_set():
                    self._output_ready.set()
                    await asyncio.sleep(0)
        except BaseException as error:
            logger.error("Physical provider effect failed: %s", type(error).__name__)
            if self._startup_ok:
                self.queue.provider_failed()
        finally:
            if self._provider is not None:
                # Stop even after failed startup/quiesce: the provider may
                # own a partially constructed physical resource.
                for callback in (self._provider.quiesce, self._provider.stop):
                    try:
                        async with asyncio.timeout(self._timeout):
                            await callback()
                    except BaseException as error:
                        clean = False
                        logger.error("Physical provider cleanup failed: %s", type(error).__name__)
            # Failed startup may still have clean physical retirement.
            # An effect failure after publication retains queue failure;
            # cleanup failure remains separate and cannot be erased.
            self._cleanup_ok = clean
            if clean:
                self._provider = None

    def close(self) -> bool:
        self._request_stop()
        if self._thread_started:
            self._worker.join(timeout=self._timeout)
            if self._worker.is_alive():
                logger.error("Physical provider cleanup receipt deadline expired")
                return False
        if not self._queue_closed:
            self._queue_clean = self.queue.close()
            self._queue_closed = self.queue.closed
        return self._cleanup_ok and self._queue_clean


class PhysicalProviderRegistry:
    """Physical effect handles only, keyed by the exact Native mount ticket."""

    def __init__(self, registrations: tuple[PhysicalRegistration, ...], *, timeout: float = 5.0) -> None:
        self._registrations: dict[str, PhysicalRegistration] = {}
        kinds: set[str] = set()
        for registration in registrations:
            if (
                not registration.provider or not registration.version or not registration.kinds
                or (registration.task_destination is not None and
                    (not registration.task_notice or not callable(registration.task_destination)))
                or type(registration.task_notice) is not bool
                or type(registration.task_card) is not bool or (registration.task_card and not registration.task_notice)
                or type(registration.task_attachment) is not bool or (registration.task_attachment and not registration.task_notice)
                or type(registration.interactive) is not bool or type(registration.sleep_notice) is not bool
                or type(registration.model_confirmation) is not bool or type(registration.cache_notice) is not bool
                or type(registration.model_menu) is not bool or (registration.model_menu and not registration.interactive)
                or type(registration.control_panel) is not bool or (registration.control_panel and not registration.interactive)
                or type(registration.reset_confirmation) is not bool or (registration.reset_confirmation and not registration.interactive)
                or type(registration.cache_hot_result) is not bool or (registration.cache_hot_result and not registration.cache_notice)
                or ((registration.model_confirmation or registration.cache_notice) and not registration.interactive)
                or (registration.lifecycle_seconds is not None and
                    (type(registration.lifecycle_seconds) not in (float, int)
                     or not 0 < registration.lifecycle_seconds <= 120))
                or registration.provider in self._registrations
                or len(set(registration.kinds)) != len(registration.kinds)
                or kinds.intersection(registration.kinds)
            ):
                raise ValueError("conflicting physical provider registration")
            self._registrations[registration.provider] = registration
            kinds.update(registration.kinds)
        self._instances: dict[str, PhysicalProviderRuntime] = {}
        self._last_ticket = 0
        self._timeout = timeout

    def open_queue(self, root: str, endpoint: str, kind: str, provider: str, version: str, ticket: str, command_menu: CommandMenu = ()) -> QueueOpening:
        # Native allocates non-wrapping process-scoped tickets. A
        # watermark fences stale/malformed attempts without a retired
        # object or unbounded per-generation membership set.
        digits = ticket.removeprefix("physical-")
        if digits == ticket or not 1 <= len(digits) <= 20 or not digits.isascii() or not digits.isdecimal():
            return -1
        number = int(digits)
        if str(number) != digits or not self._last_ticket < number < (1 << 64):
            return -1
        self._last_ticket = number
        registration = self._registrations.get(provider)
        if (
            not root or not endpoint or ticket in self._instances
            or any(instance.binding.endpoint == endpoint for instance in self._instances.values())
            or registration is None or registration.version != version or kind not in registration.kinds
        ):
            return -1
        # Detached display data, never a command parser or authority. Reject
        # an invalid catalogue instead of truncating or substituting one.
        if (not isinstance(command_menu, tuple) or len(command_menu) > 100
                or any(not isinstance(row, tuple) or len(row) != 2
                       or not isinstance(row[0], str) or not 1 <= len(row[0]) <= 32
                       or not row[0].isascii() or any(c not in "abcdefghijklmnopqrstuvwxyz0123456789_" for c in row[0])
                       or not isinstance(row[1], str) or not 1 <= len(row[1]) <= 256 or row[1] != row[1].strip()
                       or "\0" in row[1] for row in command_menu)
                or len({row[0] for row in command_menu}) != len(command_menu)):
            return -1
        binding = PhysicalBinding(Path(root), endpoint, kind, provider, version, ticket, command_menu)
        owner = PhysicalProviderRuntime(binding, registration.factory, registration.lifecycle_seconds or self._timeout, interactive=registration.interactive, sleep_notice=registration.sleep_notice,
                                        model_confirmation=registration.model_confirmation, cache_notice=registration.cache_notice,
                                        cache_hot_result=registration.cache_hot_result, reset_confirmation=registration.reset_confirmation, model_menu=registration.model_menu, control_panel=registration.control_panel, task_notice=registration.task_notice,
                                        task_attachment=registration.task_attachment, task_card=registration.task_card, task_destination=registration.task_destination)
        self._instances[ticket] = owner
        fd = owner.open()
        if fd >= 0 and registration.task_notice:
            opening = (fd, registration.interactive, registration.sleep_notice, registration.model_confirmation,
                       registration.cache_notice, registration.cache_hot_result, registration.reset_confirmation,
                       registration.model_menu, registration.control_panel, True)
            return opening if owner.destination is None else (*opening, owner.destination)
        if fd >= 0 and registration.control_panel:
            return (fd, registration.interactive, registration.sleep_notice, registration.model_confirmation, registration.cache_notice, registration.cache_hot_result, registration.reset_confirmation, registration.model_menu, True)
        if fd >= 0 and registration.model_menu:
            return (fd, registration.interactive, registration.sleep_notice, registration.model_confirmation, registration.cache_notice, registration.cache_hot_result, registration.reset_confirmation, True)
        if fd >= 0 and registration.reset_confirmation:
            return (fd, registration.interactive, registration.sleep_notice, registration.model_confirmation, registration.cache_notice, registration.cache_hot_result, True)
        if fd >= 0 and registration.cache_hot_result:
            return (fd, registration.interactive, registration.sleep_notice, registration.model_confirmation, True, True)
        if fd >= 0 and registration.cache_notice:
            return (fd, registration.interactive, registration.sleep_notice, registration.model_confirmation, True)
        if fd >= 0 and registration.model_confirmation:
            return (fd, registration.interactive, registration.sleep_notice, True)
        if fd >= 0 and registration.sleep_notice:
            return (fd, registration.interactive, True)
        return (fd, True) if fd >= 0 and registration.interactive else fd

    def take_input(self, ticket: str) -> NativeInput | None:
        return self._instances[ticket].queue.take_input()

    def route_snapshot(self, ticket: str, key: tuple[str, int] | tuple[str, int, bool]) -> str | None:
        owner = self._instances.get(ticket)
        return None if owner is None else owner.queue.route_snapshot(*key)

    def submit(self, ticket: str, presentation: NativePresentation) -> int:
        return self._instances[ticket].queue.submit(presentation)

    def submit_task_notice(self, ticket: str, notice: NativeTaskNotice) -> int:
        owner = self._instances.get(ticket)
        return -1 if owner is None else owner.queue.submit_task_notice(*notice)

    def submit_sleep_notice(self, ticket: str, notice: tuple[int, str, str]) -> int:
        owner = self._instances.get(ticket)
        return -1 if owner is None else owner.queue.submit_sleep_notice(*notice)

    def submit_cache_notice(self, ticket: str, notice: NativeCacheNotice) -> int:
        owner = self._instances.get(ticket)
        return -1 if owner is None else owner.queue.submit_cache_notice(*notice)

    def take_receipt(self, ticket: str) -> NativeReceipt | None:
        return self._instances[ticket].queue.take_receipt()

    def fence(self, ticket: str, pause: bool) -> int:
        owner = self._instances.get(ticket)
        return -1 if owner is None else owner.queue.fence(pause)

    def close_queue(self, ticket: str) -> int:
        owner = self._instances.get(ticket)
        if owner is None:
            return 0  # this exact attempted ticket has no physical owner
        if not owner.close():
            return 1
        del self._instances[ticket]
        return 0
