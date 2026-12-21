"""Per-call consent at the resident execution boundary.

The Portal turn supplies the route. Only the physical endpoint can resolve a
card. The plugin receives an awaitable request function, never the reply route.
"""
from __future__ import annotations

import asyncio
from collections.abc import Awaitable, Callable
from dataclasses import dataclass
from enum import Enum
from functools import cache
from importlib.util import module_from_spec, spec_from_file_location
from typing import Protocol
import json
import logging
import threading
from pathlib import Path

from pal.foundation.native_contracts import bind_native_factory
from pal.native_launch import installed_executable

_LOG = logging.getLogger(__name__)


class Decision(Enum):
    APPROVED = "approved"
    DENIED = "denied"
    EXPIRED = "expired"
    UNAVAILABLE = "unavailable"
    CANCELLED = "cancelled"


@dataclass(frozen=True, slots=True)
class Prompt:
    text: str
    expires_at: float | None = None


@dataclass(frozen=True, slots=True)
class Card:
    identity: str
    scope: str
    reply_target: str
    text: str
    expires_at: float | None = None


Request = Callable[[Prompt], Awaitable[Decision]]
Presenter = Callable[[Card], Awaitable[Decision]]
Route = tuple[str, str, str, str]


@dataclass(frozen=True, eq=False)
class Presentation:
    loop: asyncio.AbstractEventLoop
    present: Presenter


# Physical registrations are per runtime root and endpoint. Keep the actual
# registration object as a pin across replacement, never re-resolve by name.
_PRESENTERS: dict[tuple[str, str, str], Presentation] = {}


def attach_presenter(root: Path, endpoint: str, channel: str, present: Presenter) -> Callable[[], None]:
    key = (str(root.resolve()), endpoint, channel)
    owner = Presentation(asyncio.get_running_loop(), present)
    if _PRESENTERS.setdefault(key, owner) is not owner:
        raise ValueError("duplicate physical approval endpoint")

    def detach() -> None:
        if _PRESENTERS.get(key) is owner:
            del _PRESENTERS[key]

    return detach


def pin(root: str, route: Route | None) -> Presentation | None:
    return _PRESENTERS.get((root, route[0], route[1])) if route and all(route) else None


class _Issue(Enum):
    READY = 0
    CANCELLED = 1
    UNAVAILABLE = 2
    EXPIRED = 3


class Permit(Protocol):
    def issue_open(self, prompt: str, /) -> int: ...
    def issue(self, prompt: str, deadline: float, /) -> int: ...
    def close(self) -> int: ...
    def retired(self) -> int: ...
    def identity(self) -> str: ...
    def remaining(self) -> float: ...
    def expires_at(self) -> float: ...
    def settle(self, identity: str, operation: str, prompt: str, decision: int, /) -> int: ...


@cache
def installed_permit() -> Callable[[str], Permit]:
    image = installed_executable().parent.parent / "lib/pal-native/_pal_execution_approval.so"
    if image.is_symlink() or image.parent.is_symlink() or image.parent.parent.is_symlink() or not image.is_file():
        raise ImportError("Missing installed execution approval image")
    spec = spec_from_file_location("_pal_execution_approval", image)
    if spec is None or spec.loader is None:
        raise ImportError("Cannot load execution approval image")
    module = module_from_spec(spec)
    spec.loader.exec_module(module)
    return bind_native_factory(lambda: ((module.EXECUTION_APPROVAL_VERSION,), module.ExecutionApproval),
                               (4,), "Incompatible execution approval image")


_WIRE = (Decision.UNAVAILABLE, Decision.APPROVED, Decision.DENIED, Decision.EXPIRED, Decision.CANCELLED)


class Invocation:
    """A request can only authorize its original operation, once, while live."""

    def __init__(self, root: str, route: Route | None, owner: Presentation | None,
                 valid: Callable[[], bool], identity: tuple[str | int, ...]):
        self.root = root
        self.route = route
        self.owner = owner
        self.valid = valid
        self.identity = identity
        self._loop = asyncio.get_running_loop()
        self._thread = threading.current_thread()
        self.pending: asyncio.Task[Decision] | None = None
        self.permit: Permit | None = None
        try:
            self.permit = installed_permit()(self._operation())
        except (ImportError, RuntimeError, OSError, OverflowError, ValueError, TypeError) as exc:
            _LOG.error("Execution approval image unavailable (%s)", type(exc).__name__)

    def _operation(self) -> str:
        return json.dumps((self.identity, self.root, self.route), ensure_ascii=True, separators=(",", ":"))

    def close(self) -> None:
        # Lifecycle callbacks may originate on a resident worker. The active
        # turn/generation fence is withdrawn synchronously by the caller.
        if threading.current_thread() is self._thread:
            self._withdraw()
        else:
            self._loop.call_soon_threadsafe(self._withdraw)

    def _withdraw(self) -> None:
        if self.permit is not None and not self.permit.close():
            raise RuntimeError("Execution approval retirement failed")
        task = self.pending
        if task is not None and not task.done():
            task.cancel()

    async def request(self, prompt: Prompt) -> Decision:
        if asyncio.get_running_loop() is not self._loop or self.pending is not None:
            return Decision.CANCELLED
        permit = self.permit
        if not self.valid():
            return Decision.CANCELLED
        if permit is None:
            return Decision.UNAVAILABLE
        if not self.route or not self.owner or pin(self.root, self.route) is not self.owner:
            if permit.retired():
                return Decision.CANCELLED
            self.close()
            return Decision.UNAVAILABLE
        try:
            issued = _Issue(permit.issue_open(prompt.text) if prompt.expires_at is None
                            else permit.issue(prompt.text, float(prompt.expires_at)))
            if issued is _Issue.CANCELLED:
                return Decision.CANCELLED
            if issued is _Issue.EXPIRED:
                return Decision.EXPIRED
            if issued is not _Issue.READY:
                return Decision.UNAVAILABLE
            remaining = None if prompt.expires_at is None else permit.remaining()
            if remaining is not None and remaining <= 0:
                self.close()
                return Decision.EXPIRED if remaining == 0 else Decision.CANCELLED
            card = Card(permit.identity(), self.route[3], self.route[2], prompt.text, prompt.expires_at)
        except (RuntimeError, OSError, OverflowError, ValueError, TypeError) as exc:
            self.close()
            _LOG.error("Execution approval issue failed (%s)", type(exc).__name__)
            return Decision.UNAVAILABLE

        async def ask() -> Decision:
            assert self.owner is not None
            if permit.retired() or not self.valid() or self.owner.loop.is_closed() or pin(self.root, self.route) is not self.owner:
                return Decision.CANCELLED
            coro = self.owner.present(card)
            try:
                sent = asyncio.run_coroutine_threadsafe(coro, self.owner.loop)
            except RuntimeError:
                coro.close()
                raise
            return await asyncio.wrap_future(sent)

        self.pending = asyncio.create_task(ask())
        decision = Decision.CANCELLED
        try:
            async with asyncio.timeout(remaining):
                result = await self.pending
                decision = result if type(result) is Decision else Decision.UNAVAILABLE
        except TimeoutError:
            decision = Decision.EXPIRED
        except asyncio.CancelledError:
            if not permit.retired():
                raise
        except Exception as exc:
            _LOG.warning("Approval presentation unavailable (%s)", type(exc).__name__)
            decision = Decision.UNAVAILABLE
        finally:
            self.pending = None
            if not self.valid() or pin(self.root, self.route) is not self.owner:
                decision = Decision.CANCELLED
            if permit.retired():
                settled = _WIRE.index(Decision.CANCELLED)
            else:
                settled = permit.settle(card.identity, self._operation(), card.text, _WIRE.index(decision))
        return _WIRE[settled]
