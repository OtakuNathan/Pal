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
import hashlib
import json
import logging
import math
from pathlib import Path
import secrets
import time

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
    expires_at: float


@dataclass(frozen=True, slots=True)
class Card:
    identity: str
    scope: str
    reply_target: str
    text: str
    expires_at: float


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


class Permit(Protocol):
    def settle(self, identity: str, binding: str, decision: int, /) -> int: ...


@cache
def installed_permit() -> Callable[[str, str, int], Permit]:
    image = installed_executable().parent.parent / "lib/pal-native/_pal_execution_approval.so"
    if image.is_symlink() or image.parent.is_symlink() or image.parent.parent.is_symlink() or not image.is_file():
        raise ImportError("Missing installed execution approval image")
    spec = spec_from_file_location("_pal_execution_approval", image)
    if spec is None or spec.loader is None:
        raise ImportError("Cannot load execution approval image")
    module = module_from_spec(spec)
    spec.loader.exec_module(module)
    return bind_native_factory(lambda: ((module.EXECUTION_APPROVAL_VERSION,), module.ExecutionApproval),
                               (1,), "Incompatible execution approval image")


_WIRE = (Decision.UNAVAILABLE, Decision.APPROVED, Decision.DENIED, Decision.EXPIRED, Decision.CANCELLED)


class Invocation:
    """A request can only authorize its original operation, once, while live."""

    def __init__(self, root: str, route: Route | None, owner: Presentation | None,
                 valid: Callable[[], bool], identity: tuple[str | int, ...]):
        self.root = root
        self.route = route
        self.owner = owner
        self.valid = valid
        self.digest = hashlib.sha256(json.dumps(identity, ensure_ascii=True).encode()).hexdigest()
        self.used = False
        self.closed = False
        self.pending: asyncio.Task[Decision] | None = None

    def close(self) -> None:
        self.closed = True
        task = self.pending
        if task is not None and not task.done():
            task.get_loop().call_soon_threadsafe(task.cancel)

    async def request(self, prompt: Prompt) -> Decision:
        if self.used or self.closed or not self.valid():
            return Decision.CANCELLED
        self.used = True
        if not self.route or not self.owner or pin(self.root, self.route) is not self.owner:
            return Decision.UNAVAILABLE
        if not prompt.text.strip() or not math.isfinite(prompt.expires_at):
            return Decision.UNAVAILABLE
        remaining = min(300.0, prompt.expires_at - time.time())
        if remaining <= 0:
            return Decision.EXPIRED
        deadline = time.monotonic() + remaining
        card = Card(secrets.token_hex(16), self.route[3], self.route[2],
                    prompt.text, min(prompt.expires_at, time.time() + remaining))

        # Bind both the caller and the normalized operation presented to the user.
        binding = hashlib.sha256(json.dumps((self.digest, self.root, self.route, card.text,
                                             card.expires_at), ensure_ascii=True).encode()).hexdigest()
        try:
            permit = installed_permit()(card.identity, binding, math.ceil(remaining * 1000))
        except (ImportError, RuntimeError, OSError) as exc:
            _LOG.error("Execution approval image unavailable (%s)", type(exc).__name__)
            return Decision.UNAVAILABLE

        async def ask() -> Decision:
            assert self.owner is not None
            if self.closed or self.owner.loop.is_closed():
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
            if not self.closed:
                raise
        except Exception as exc:
            _LOG.warning("Approval presentation unavailable (%s)", type(exc).__name__)
            decision = Decision.UNAVAILABLE
        finally:
            self.pending = None
            if self.closed or not self.valid() or pin(self.root, self.route) is not self.owner:
                decision = Decision.CANCELLED
            if time.monotonic() >= deadline or time.time() >= prompt.expires_at:
                decision = Decision.EXPIRED
            settled = permit.settle(card.identity, binding, _WIRE.index(decision))
        return _WIRE[settled]
