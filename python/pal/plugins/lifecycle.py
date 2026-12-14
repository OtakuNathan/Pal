from __future__ import annotations

import asyncio
import inspect
import threading
from contextlib import asynccontextmanager, contextmanager
from dataclasses import dataclass, field
from typing import TYPE_CHECKING, Any, Awaitable, Callable, Generic, Protocol, TypeVar, overload, cast
from collections.abc import Sequence
from pal.plugins.native_scope_cleanup import NativeScopeCleanup

from pal.shared.ports import PortKey
from pal.shared.diagnostics import exception_report

if TYPE_CHECKING:
    from pal.core.main_context import MainContext
    from pal.core.event_source_registry import EventSourceRegistry
    from pal.core.event_handler_registry import EventHandlerRegistry
    from pal.core.prompt_fragment_registry import PromptFragmentRegistryPort

T = TypeVar("T")
R = TypeVar("R")

from pal.core.module_registry import ModuleHandle
from pal.core.registration_state import RegistrationPhase, RegistrationPort, RegistrationState


Cleanup = Callable[[], Any]


class _StagedRegistry(Generic[R]):
    def __init__(self, real: R, scope: "PluginScope") -> None:
        self._real = real
        self._scope = scope


class _StagedEventSources(_StagedRegistry["EventSourceRegistry"]):
    def attach(self, module_id, source) -> None:
        if self._scope.published:
            self._real.attach(module_id, source)

    def iter_sources(self):
        return self._real.iter_sources()

    def detach_module(self, module_id, *, expected_sources):
        return self._real.detach_module(module_id, expected_sources=expected_sources)

    @property
    def sources(self):
        return self._real.sources


class _StagedEventHandlers(_StagedRegistry["EventHandlerRegistry"]):
    def register(self, event_kind, handler, *, owner, module_id=None) -> None:
        if self._scope.published:
            self._real.register(event_kind, handler, owner=owner, module_id=module_id)

    def matching(self, event_kind):
        return self._real.matching(event_kind)

    def detach_module(self, module_id, *, expected_owner=None):
        return self._real.detach_module(module_id, expected_owner=expected_owner)

    @property
    def handlers(self):
        return self._real.handlers


class _StagedPromptFragments(_StagedRegistry["PromptFragmentRegistryPort"]):
    def register(self, provider) -> None:
        if self._scope.published:
            self._real.register(provider)

    def unregister(self, provider_id) -> None:
        self._real.unregister(provider_id)

    def unregister_module(self, module_id):
        return self._real.unregister_module(module_id)

    def list_for_prompt(self):
        return self._real.list_for_prompt()

    @property
    def providers(self):
        return self._real.providers


class _StagedModuleRegistry:
    def __init__(self, real: Any, scope: "PluginScope") -> None:
        self._real = real
        self._scope = scope

    def get(self, module_id: str) -> ModuleHandle | None:
        current = self._real.get(module_id)
        if current is not None:
            return current
        handle = self._scope.handle
        return handle if handle is not None and handle.module_id == module_id else None

    def require(self, module_id: str) -> ModuleHandle:
        handle = self.get(module_id)
        if handle is None:
            raise KeyError(f"unknown module: {module_id}")
        return handle


class _StagedExecutionRuntime:
    def __init__(self, real: Any, scope: "PluginScope") -> None:
        self._real = real
        self._scope = scope

    def register_provider_ref(self, provider_id: str, provider: Any, *, owner_id: str) -> None:
        if self._scope.published:
            self._real.register_provider_ref(provider_id, provider, owner_id=owner_id)

    def unregister_provider_ref(self, provider_id: str, *, expected: object) -> None:
        if self._scope.published:
            self._real.unregister_provider_ref(provider_id, expected=expected)

    def __getattr__(self, name: str) -> Any:
        return getattr(self._real, name)


class StagedMainContext:
    """Context facade that keeps a candidate generation private until commit."""

    def __init__(self, real: MainContext, scope: "PluginScope") -> None:
        self._real = real
        self._scope = scope
        self.module_registry = _StagedModuleRegistry(real.module_registry, scope)
        self.execution_runtime = _StagedExecutionRuntime(real.execution_runtime, scope)
        self.event_source_registry = _StagedEventSources(real.event_source_registry, scope)
        self.event_handler_registry = _StagedEventHandlers(real.event_handler_registry, scope)
        self.prompt_fragment_registry = _StagedPromptFragments(real.prompt_fragment_registry, scope)

    def register_module(self, handle: ModuleHandle) -> None:
        if self._scope.handle is not None and self._scope.handle is not handle:
            raise ValueError("a plugin generation may publish exactly one module handle")
        self._scope.handle = handle

    def unregister_module(self, handle: ModuleHandle) -> bool:
        if (self._scope.registration.phase is RegistrationPhase.PREPARING
                and self._real.module_registry.get(handle.module_id) is not handle
                and self._scope.handle is handle):
            self._scope.handle = None
            return True
        return self._real.unregister_module(handle)

    @overload
    def require_port(self, key: PortKey[T]) -> T: ...

    @overload
    def require_port(self, key: str) -> Any: ...

    def require_port(self, key: PortKey[T] | str) -> T | Any:
        return self._real.require_port(key)

    def publish_module_capabilities(self, handle, *, notify=True):
        if self._scope.published:
            return self._real.publish_module_capabilities(handle, notify=notify)
        return []

    def withdraw_module_capabilities(self, handle):
        if self._scope.published:
            return self._real.withdraw_module_capabilities(handle)
        return []

    @property
    def native_model_service(self) -> bool:
        """Immutable resident inference policy, shared with staged plugins."""
        return self._real.native_model_service

    @property
    def port_registry(self):
        return self._real.port_registry

    @property
    def introspection_registry(self):
        return self._real.introspection_registry

    @property
    def lifecycle_owner_registry(self):
        return self._real.lifecycle_owner_registry

    @property
    def turn_event_bus(self):
        return self._real.turn_event_bus

    @property
    def core_event_bus(self):
        return self._real.core_event_bus

    @property
    def capability_registry(self):
        return self._real.capability_registry


class EventSubscriptions:
    """Subscription lifetime shared by the resident adapter and the legacy scope."""

    if TYPE_CHECKING:
        core_context: Any
        _core_subscriptions: list[Any]

        @property
        def published(self) -> bool: ...

        def defer(self, cleanup: Cleanup) -> Cleanup: ...

    def subscribe_core_events(self, topics=None, *, max_pending=128):
        """Read system observations in a plugin-owned worker, never inline I/O."""
        from pal.core.core_events import ALL_CORE_TOPICS

        subscription = self.core_context.core_event_bus.open_subscription(
            ALL_CORE_TOPICS if topics is None else topics,
            max_pending=max_pending, active=self.published,
        )
        self._core_subscriptions.append(subscription)
        self.defer(subscription.close)
        return subscription

    def publish_core_subscriptions(self):
        for subscription in self._core_subscriptions:
            subscription.activate()


@dataclass
class PluginScope(EventSubscriptions):
    core_context: Any
    plugin_id: str
    cleanups: Sequence[Cleanup] = field(default_factory=list)
    handle: ModuleHandle | None = None
    registration: RegistrationPort = field(default_factory=RegistrationState)
    cleanup_stack: NativeScopeCleanup | None = field(default=None, repr=False)
    _core_subscriptions: list[Any] = field(default_factory=list, repr=False)
    _pending_cleanup: asyncio.Future[Any] | None = field(default=None, init=False, repr=False)

    def __post_init__(self) -> None:
        if self.cleanup_stack is not None:
            for callback in self.cleanups:
                self.cleanup_stack.register(callback)
            self.cleanups = self.cleanup_stack
        self.context = StagedMainContext(self.core_context, self)

    @property
    def published(self) -> bool:
        return self.registration.publishing

    @property
    def owns_registration(self) -> bool:
        return self.handle is not None and self.core_context.module_registry.get(self.handle.module_id) is self.handle

    def begin_retirement(self) -> None:
        # A closed scope no longer needs to consult a retired module roster.
        if self.registration.phase is not RegistrationPhase.CLOSED:
            self.registration.begin_retirement(owns_registration=self.owns_registration)

    def defer(self, cleanup: Cleanup) -> Cleanup:
        if self.cleanup_stack is not None:
            self.cleanup_stack.register(cleanup)
        else:
            cast(list[Cleanup], self.cleanups).append(cleanup)
        return cleanup

    def track_task(self, task: asyncio.Task[Any]) -> asyncio.Task[Any]:
        cancellation_requested = False

        def cancel() -> None:
            nonlocal cancellation_requested
            if task.done():
                return
            loop = task.get_loop()
            try:
                current = asyncio.get_running_loop()
            except RuntimeError:
                current = None
            if current is loop:
                if not cancellation_requested:
                    cancellation_requested = True
                    task.cancel()
                # A synchronous lifecycle call cannot join its own event loop.
                # Keep this cleanup for retry instead of releasing live resources.
                raise RuntimeError("Plugin task cancellation is pending; retry detach after the task exits")
            if not loop.is_running():
                raise RuntimeError("Plugin task loop is stopped with unfinished work")
            finished = threading.Event()
            def request_cancel():
                nonlocal cancellation_requested
                task.add_done_callback(lambda _: finished.set())
                if not cancellation_requested:
                    cancellation_requested = True
                    task.cancel()
            loop.call_soon_threadsafe(request_cancel)
            if not finished.wait(timeout=10):
                raise RuntimeError("Plugin task has not completed cancellation; retry detach")

        self.defer(cancel)
        return task

    def absorb_handle_cleanups(self, handle: ModuleHandle) -> None:
        for callback in handle.cleanup_callbacks:
            self.defer(callback)
        handle.cleanup_callbacks.clear()
        if callable(handle.shutdown_async):
            self.defer(handle.shutdown_async)
            handle.shutdown_async = None
            handle.shutdown_sync = None
        elif callable(handle.shutdown_sync):
            self.defer(handle.shutdown_sync)
            handle.shutdown_sync = None

    def close(self) -> list[str]:
        if self.cleanup_stack is not None:
            return self.cleanup_stack.close(_run_awaitable)
        while self.cleanups:
            cleanup = self.cleanups[-1]
            try:
                result = self._pending_cleanup if self._pending_cleanup is not None else cleanup()
                if asyncio.isfuture(result):
                    # A sync hook can return work already scheduled on the
                    # caller's loop. Never replay that hook while it runs or
                    # block the loop it needs in order to finish.
                    self._pending_cleanup = result
                    if not result.done():
                        raise RuntimeError("plugin cleanup task remains pending; retry after it settles")
                    self._pending_cleanup = None
                    result.result()
                elif inspect.isawaitable(result):
                    _run_awaitable(result)
            except (Exception, asyncio.CancelledError) as exc:
                # LIFO registration expresses dependencies: a task registered
                # after its resource must finish before that resource closes.
                # Retain both the failed step and all earlier dependencies.
                return [exception_report(exc)]
            cast(list[Cleanup], self.cleanups).pop()
        return []


def _run_awaitable(value: Awaitable[Any]) -> Any:
    try:
        asyncio.get_running_loop()
    except RuntimeError:
        return asyncio.run(value)
    result: list[Any] = []
    error: list[BaseException] = []

    def runner() -> None:
        try:
            result.append(asyncio.run(value))
        except BaseException as exc:  # pragma: no cover - defensive thread bridge
            error.append(exc)

    thread = threading.Thread(target=runner, name="pal-plugin-await", daemon=True)
    thread.start()
    thread.join()
    if error:
        raise error[0]
    return result[0] if result else None


class GenerationCleanupPort(Protocol):
    @property
    def started(self) -> bool: ...
    @property
    def errors(self) -> tuple[str, ...]: ...
    @property
    def released(self) -> bool: ...
    def begin(self) -> None: ...
    def fail(self, errors: tuple[str, ...]) -> None: ...
    def release(self) -> None: ...


@dataclass
class PortableGenerationCleanup:
    started: bool = False
    errors: tuple[str, ...] = ()
    released: bool = False

    def begin(self) -> None:
        if self.released:
            raise RuntimeError("plugin generation cleanup already released")
        self.started = True

    def fail(self, errors: tuple[str, ...]) -> None:
        if not errors:
            raise ValueError("plugin cleanup failure has no diagnostic")
        self.begin()
        self.errors = errors

    def release(self) -> None:
        if self.released:
            raise RuntimeError("plugin generation cleanup already released")
        self.released = True


@dataclass
class PluginGeneration:
    number: int
    instance: Any
    scope: PluginScope
    handle: ModuleHandle
    cleanup: GenerationCleanupPort = field(default_factory=PortableGenerationCleanup)

    @property
    def cleanup_errors(self) -> tuple[str, ...]:
        return self.cleanup.errors

    @property
    def cleanup_started(self) -> bool:
        return self.cleanup.started

    def begin_cleanup(self) -> None:
        self.cleanup.begin()

    def retain_cleanup_failure(self, errors: tuple[str, ...]) -> None:
        self.cleanup.fail(errors)

    def release_membership(self) -> None:
        self.cleanup.release()
