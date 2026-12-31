"""Provider-local physical lifecycle for the optional Native channel edge.

The C++ hub owns declaration, admission, publication and withdrawal. This
module owns only an explicitly registered provider instance's physical
event loop and normalized queue. No Python core/runtime/turn is assembled.
"""
from __future__ import annotations

import asyncio
from collections.abc import Awaitable, Callable
from dataclasses import dataclass
import logging
from pathlib import Path
import threading
from typing import Protocol

from pal.channel.native_data import Row
from pal.channel.native_echo import EchoMailbox, EchoTarget
from pal.channel.native_physical_queue import (
    NativeBody, NativeCacheNotice, NativeFrame, NativeInput, NativePhysicalQueue, NativePresentation, NativeReceipt, NativeTaskNotice,
)
from pal.shared.agent_io import ChannelEnvelope, ResponseHandle


logger = logging.getLogger(__name__)
IngressOffer = Callable[[ChannelEnvelope, str, NativeBody], bool]
CommandMenu = tuple[tuple[str, str], ...]
PeerCall = Callable[[str, bytes], Awaitable[bytes]]


@dataclass(frozen=True, slots=True)
class PhysicalBinding:
    runtime_root: Path
    endpoint: str
    kind: str
    provider: str
    version: str
    ticket: str
    command_menu: CommandMenu = ()
    endpoint_record: Row | None = None
    peer_call: PeerCall | None = None
    bindings: tuple[tuple[str, str], ...] = ()
    selection_ack: bool = False


class PhysicalProvider(Protocol):
    """The four effects belong exclusively to the provider's own lane.

    A successful return from render means physical delivery completed, not
    merely accepted into another outbox. No tool or model port is present.
    """

    async def start(self) -> None: ...
    async def render(self, handle: ResponseHandle, frames: tuple[NativeFrame, ...], kind: str) -> None: ...
    async def quiesce(self) -> None: ...
    async def stop(self) -> None: ...


MenuUpdate = Callable[[PhysicalProvider, CommandMenu], Awaitable[None]]


def _valid_menu(command_menu: CommandMenu) -> bool:
    if type(command_menu) is not tuple or len(command_menu) > 100:
        return False
    names: set[str] = set()
    for row in command_menu:
        if type(row) is not tuple or len(row) != 2:
            return False
        name, description = row
        if (type(name) is not str or not 1 <= len(name) <= 32 or name in names
                or any(c not in "abcdefghijklmnopqrstuvwxyz0123456789_" for c in name)
                or type(description) is not str or not 1 <= len(description) <= 256
                or description != description.strip() or "\0" in description):
            return False
        names.add(name)
    return True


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
    menu_update: MenuUpdate | None = None
    current_turn_final_only: bool = False
    # Exact required set of nonempty, trimmed credential strings. Empty disables rotation.
    auth_fields: tuple[str, ...] = ()
    selection_ack: bool = False


class PhysicalProviderRuntime:
    """One language-owned transport instance, retained until its exact join."""

    def __init__(self, binding: PhysicalBinding, factory: ProviderFactory, timeout: float, *, interactive: bool = False, sleep_notice: bool = False,
                 model_confirmation: bool = False, cache_notice: bool = False, cache_hot_result: bool = False, reset_confirmation: bool = False, model_menu: bool = False, control_panel: bool = False,
                 task_notice: bool = False, task_attachment: bool = False, task_card: bool = False,
                 task_destination: Callable[[PhysicalProvider], TaskDestination | None] | None = None,
                 menu_update: MenuUpdate | None = None) -> None:
        self._menu_update = menu_update
        self._menu_task: asyncio.Task[None] | None = None
        self._pending_menu: CommandMenu | None = None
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
        self.echo: EchoMailbox | None = None
        self._queue_closed = False
        self._queue_clean = False
        self.queue = NativePhysicalQueue(binding.endpoint, self._notify_output, interactive=interactive, sleep_notice=sleep_notice, selection_ack=binding.selection_ack,
                                         model_confirmation=model_confirmation, cache_notice=cache_notice, cache_hot_result=cache_hot_result, reset_confirmation=reset_confirmation, model_menu=model_menu, control_panel=control_panel, task_notice=task_notice,
                                         task_attachment=task_attachment, task_card=task_card)
        self._worker = threading.Thread(target=self._run, name="pal-physical-provider", daemon=True)
        self._thread_started = False
        self.auth_fields: tuple[str, ...] | None = None

    async def visit(self, callback: Callable[[PhysicalProvider], Awaitable[bytes]]) -> bytes:
        """A provider-local service executes on its own physical loop."""
        async def handle() -> bytes:
            if not self._startup_ok or self._stop.is_set() or self._provider is None:
                raise LookupError("Endpoint not available")
            return await callback(self._provider)

        loop = self._loop
        if loop is None or loop.is_closed():
            raise LookupError("Endpoint retired")
        return await asyncio.wrap_future(asyncio.run_coroutine_threadsafe(handle(), loop))

    def refresh_menu(self, menu: CommandMenu) -> bool:
        if self._menu_update is None:
            return True
        loop = self._loop
        if loop is None or self._stop.is_set() or not self._startup_ok:
            return False
        try:
            loop.call_soon_threadsafe(self._schedule_menu, menu)
            return True
        except RuntimeError:
            return False

    def _schedule_menu(self, menu: CommandMenu) -> None:
        if self._stop.is_set() or self._provider is None:
            return
        self._pending_menu = menu
        if self._menu_task is None or self._menu_task.done():
            self._menu_task = asyncio.create_task(self._refresh_menu())

    async def _refresh_menu(self) -> None:
        # Serialize presentation effects and coalesce pending snapshots.
        # A slow older update must never overwrite its successor.
        while self._pending_menu is not None and not self._stop.is_set():
            menu, self._pending_menu = self._pending_menu, None
            if self._provider is None or self._menu_update is None:
                return
            try:
                async with asyncio.timeout(self._timeout):
                    await self._menu_update(self._provider, menu)
            except Exception as error:
                logger.error("Channel menu update failed: %s", type(error).__name__)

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
            if isinstance(self._provider, EchoTarget):
                try:
                    self.echo = EchoMailbox(self.queue.echo_target, self._provider)
                except (OSError, NotImplementedError) as error:
                    logger.warning("Tool echo unavailable (%s)", type(error).__name__)
            self._startup_ok = True
            self._ready.set()
            while not self._stop.is_set():
                await self._output_ready.wait()
                self._output_ready.clear()
                for _ in range(8):
                    if self.echo is not None:
                        self.echo.drain()
                        if self.echo.activity and self.echo.pending:
                            # Give the workspace a chance to enqueue before a terminal
                            # frame closes the request. Never wait on a renderer.
                            await asyncio.sleep(0)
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
            self._stop.set()
            if self.echo is not None:
                await self.echo.stop()
            if self._menu_task is not None:
                self._menu_task.cancel()
                try:
                    await self._menu_task
                except asyncio.CancelledError:
                    pass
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
        if self.echo is not None:
            self.echo.close()
            self.echo = None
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
                (registration.menu_update is not None and not callable(registration.menu_update))
                or type(registration.auth_fields) is not tuple
                or any(type(key) is not str or not key.isascii() or not key.isidentifier()
                       or key in {"paired", "auth_keys"} for key in registration.auth_fields)
                or len(set(registration.auth_fields)) != len(registration.auth_fields)
                or not registration.provider or not registration.version or not registration.kinds
                or (registration.task_destination is not None and
                    (not registration.task_notice or not callable(registration.task_destination)))
                or type(registration.current_turn_final_only) is not bool
                or type(registration.task_notice) is not bool
                or type(registration.task_card) is not bool or (registration.task_card and not registration.task_notice)
                or type(registration.task_attachment) is not bool or (registration.task_attachment and not registration.task_notice)
                or type(registration.interactive) is not bool or type(registration.sleep_notice) is not bool
                or type(registration.selection_ack) is not bool or (registration.selection_ack and not registration.interactive)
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

    def open_queue(self, root: str, endpoint: str, kind: str, provider: str, version: str, ticket: str, command_menu: CommandMenu = (), *, endpoint_record: Row | None = None, peer_call: PeerCall | None = None, bindings: tuple[tuple[str, str], ...] = (), selection_ack: bool = False) -> QueueOpening:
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
        if not _valid_menu(command_menu):
            return -1
        binding = PhysicalBinding(Path(root), endpoint, kind, provider, version, ticket, command_menu, endpoint_record, peer_call, bindings,
                                  selection_ack=selection_ack and registration.selection_ack)
        owner = PhysicalProviderRuntime(binding, registration.factory, registration.lifecycle_seconds or self._timeout, interactive=registration.interactive, sleep_notice=registration.sleep_notice,
                                        model_confirmation=registration.model_confirmation, cache_notice=registration.cache_notice,
                                        cache_hot_result=registration.cache_hot_result, reset_confirmation=registration.reset_confirmation, model_menu=registration.model_menu, control_panel=registration.control_panel, task_notice=registration.task_notice,
                                        task_attachment=registration.task_attachment, task_card=registration.task_card, task_destination=registration.task_destination, menu_update=registration.menu_update)
        self._instances[ticket] = owner
        fd = owner.open()
        if fd >= 0:
            owner.auth_fields = registration.auth_fields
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

    def refresh_menu(self, menu: CommandMenu) -> int:
        if not _valid_menu(menu):
            return -1
        refused = 0
        for owner in self._instances.values():
            if not owner.refresh_menu(menu):
                refused += 1
        return refused

    async def visit(self, ticket: str, callback: Callable[[PhysicalProvider], Awaitable[bytes]]) -> bytes:
        owner = self._instances.get(ticket)
        if owner is None:
            raise LookupError("Endpoint retired")
        return await owner.visit(callback)

    def auth_fields(self, ticket: str) -> tuple[str, ...] | None:
        owner = self._instances.get(ticket)
        return None if owner is None else owner.auth_fields

    def tool_activity(self, ticket: str) -> int:
        owner = self._instances.get(ticket)
        if owner is None or owner.echo is None:
            return -1
        return int(owner.echo.activity)

    def current_turn_final_only(self, ticket: str) -> bool:
        binding = self._instances[ticket].binding
        return self._registrations[binding.provider].current_turn_final_only

    def echo_fd(self, ticket: str) -> int:
        owner = self._instances.get(ticket)
        if owner is None:
            return -2
        return -1 if owner.echo is None else owner.echo.fileno()

    def accepts_selection_ack(self, ticket: str) -> bool:
        return self._instances[ticket].binding.selection_ack

    def accept_selection(self, ticket: str, request: str, token: int) -> bool:
        return self._instances[ticket].queue.accept_selection(request, token)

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
        owner.auth_fields = None
        if not owner.close():
            return 1
        del self._instances[ticket]
        return 0
