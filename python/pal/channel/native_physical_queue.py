"""Detached human input and presentation at the optional Native channel edge.

No core context, model, execution or control owner is constructed here. A
provider's own lane normalizes input and renders presentation. The Native
lane only dequeues/queues bounded values through the Portal contract.
"""
from __future__ import annotations

from collections import deque
from collections.abc import Awaitable, Callable
from copy import deepcopy
from dataclasses import dataclass
import asyncio
import json
import logging
import os
import time
from typing import Literal

from pal.shared.agent_io import ChannelEnvelope, ResponseHandle
from pal.shared.enums import EventKind, SourceKind


NativeInteraction = tuple[Literal["interaction", "model_confirmation", "cache_notice", "reset_confirmation", "model_menu", "control_panel"], str, str, str | None]
NativeTextPart = tuple[Literal["text"], str]
NativeInlineImagePart = tuple[Literal["image"], str, str]  # data URI, media type
NativeHumanPart = NativeTextPart | NativeInlineImagePart
NativeBody = str | tuple[NativeHumanPart, ...] | NativeInteraction
NativeInput = tuple[str, str, int, NativeBody]
NativeFrame = tuple[str, ...]
NativePresentation = tuple[int, str, int, tuple[NativeFrame, ...], int, str]
NativeReceipt = tuple[int, int, int]
TaskFile = tuple[str, str, str, str, str]
NativeTaskNotice = tuple[int, str, str, str, str | TaskFile | tuple[str, str]]


class TaskRouteRefused(Exception):
    """The provider proved that no task delivery was attempted."""


@dataclass(frozen=True, slots=True)
class _TaskNotice:
    ticket: int
    scope: str
    handle: ResponseHandle
    delivery_id: str
    content: str | TaskFile | tuple[str, str]


CacheNoticeShow = tuple[Literal["show"], str, str, str, str, int, int, str]
CacheNoticeWithdraw = tuple[Literal["withdraw"], str]
CacheHotResult = tuple[Literal["result"], str, Literal["compacted", "unavailable", "failed"], str | None, bool]
CacheNoticeProjection = CacheNoticeShow | CacheNoticeWithdraw | CacheHotResult
NativeCacheNotice = tuple[int, str, str, CacheNoticeProjection]

# Fixed detached Memory maintenance presentation; no caller-provided text.
SLEEP_NOTICE_TEXT = "切换记忆后端将触发 Pal 睡眠。睡眠期间暂不接收新对话，完成切换后会恢复。"
SLEEP_NOTICE_EXTENT = len(SLEEP_NOTICE_TEXT.encode("utf-8"))


@dataclass(frozen=True, slots=True)
class _SleepNotice:
    ticket: int
    request: str
    token: int
    target: str


@dataclass(frozen=True, slots=True)
class _ObservedRoute:
    request: str
    token: int
    target: str
    handle: ResponseHandle
    actor: str

@dataclass(slots=True)
class _CacheRoute:
    route: _ObservedRoute
    choices: tuple[str, str, str]
    started: bool = False
    withdraw_pending: bool = False


@dataclass(frozen=True, slots=True)
class _CacheNotice:
    ticket: int
    route: _ObservedRoute
    projection: CacheNoticeProjection


def _opaque(value: object) -> bool:
    return isinstance(value, str) and bool(value) and len(value) <= 256 and value.isascii() and "\0" not in value


def valid_cache_projection(value: CacheNoticeProjection) -> bool:
    if not isinstance(value, tuple) or len(value) < 2 or not _opaque(value[1]) or not value[1].startswith("cache_warm_"):
        return False
    if value[0] == "result":
        if len(value) != 5:
            return False
        _, _, outcome, proposal, unconfirmed = value
        if proposal is not None:
            if not isinstance(proposal, str) or not proposal or "\0" in proposal:
                return False
            try:
                if len(proposal.encode("utf-8")) > 1024 * 1024:
                    return False
            except UnicodeError:
                return False
        return (outcome in ("compacted", "unavailable", "failed")
                and type(unconfirmed) is bool
                and (not unconfirmed and proposal is None or outcome == "compacted")
                and (proposal is None or not unconfirmed))
    if value[0] == "withdraw":
        return len(value) == 2
    if value[0] != "show" or len(value) != 8:
        return False
    _, _, compact, dismiss, disable, tokens, seconds, reason = value
    return (all(_opaque(token) for token in (compact, dismiss, disable))
            and len({compact, dismiss, disable}) == 3
            and type(tokens) is int and 0 < tokens < (1 << 64)
            and type(seconds) is int and 0 < seconds < (1 << 64)
            and reason in ("none", "no_eligible_keepalive_anchor", "renewal_not_confirmed", "reasoning_removed"))


class NativePhysicalQueue:
    """One physical endpoint's queues; the provider lane owns render effects.

    Python callers operate with the GIL. Notifications are hints, not delivery
    receipts. A presentation is admitted before the provider calls render;
    only successful render publishes a successful receipt.
    """

    CAPACITY = 64
    # The five-minute native watchdog owns lost receipts and non-cooperative
    # lanes. Charge FIFO wait to this budget so a backlog cannot outrun it.
    DELIVERY_SECONDS = 15.0

    def __init__(self, endpoint_id: str, notify_output: Callable[[], None], *, interactive: bool = False, sleep_notice: bool = False,
                 model_confirmation: bool = False, cache_notice: bool = False, cache_hot_result: bool = False, reset_confirmation: bool = False, model_menu: bool = False, control_panel: bool = False,
                 task_notice: bool = False, task_attachment: bool = False, task_card: bool = False, selection_ack: bool = False) -> None:
        self.endpoint_id = endpoint_id
        self.interactive = interactive
        self.selection_ack = selection_ack
        self._selections: dict[str, tuple[str, str, str, str]] = {}
        self._model_confirmation = model_confirmation
        self._sleep_notice = sleep_notice
        self._cache_notice = cache_notice
        self._cache_hot_result = cache_hot_result
        self._reset_confirmation = reset_confirmation
        self._model_menu = model_menu
        self._control_panel = control_panel
        self._task_notice = task_notice
        self._task_attachment = task_attachment
        self._task_card = task_card
        self._cache_routes: dict[str, _CacheRoute] = {}
        self._observed: _ObservedRoute | None = None
        self._hot_result_admitted = False
        self._notify_output = notify_output
        self._input: deque[NativeInput] = deque()
        self._output: deque[tuple[float, NativePresentation | _SleepNotice | _CacheNotice | _TaskNotice]] = deque()
        self._receipts: deque[NativeReceipt] = deque()
        # Provider-private reply authority and its existing durable snapshot
        # stay with the physical owner. The queue carries only an exact token.
        self._routes: dict[str, tuple[ResponseHandle, int, str, str]] = {}
        self._next_route = 1
        self._inflight = 0
        # Only the Native caller submits and takes receipts. Count that
        # credit independently of provider-lane dequeue/render timing.
        self._outstanding = 0
        self._closed = False
        self._fenced = False
        self._offering = False
        self._failed = False
        self._read, self._write = os.pipe()
        try:
            os.set_blocking(self._read, False)
            os.set_blocking(self._write, False)
        except BaseException:
            os.close(self._read)
            os.close(self._write)
            raise

    @property
    def wake_fd(self) -> int:
        return self._read

    def _wake(self) -> None:
        try:
            os.write(self._write, b"\x01")
        except BlockingIOError:
            # A saturated pipe already has a pending notification.
            pass
        except OSError:
            # A broken notification must not strand the Native observer
            # with an assumed live writer. EOF is a physical fault.
            self._failed = True
            fd, self._write = self._write, -1
            if fd >= 0:
                try:
                    os.close(fd)
                except OSError as error:
                    logging.getLogger(__name__).error("Physical wake cleanup failed: %s", type(error).__name__)
            raise

    def fence(self, pause: bool) -> int:
        """The single ingress lane must finish its current offer before retirement."""
        if self._closed or self._failed:
            return -1
        self._fenced = pause
        if pause and (self._offering or self._routes or self._input or self._outstanding
                      or self._inflight or self._cache_routes or self._output or self._receipts):
            self._fenced = False
            return 1
        return 0

    def offer(self, envelope: ChannelEnvelope, actor: str, body: NativeBody) -> bool:
        if self._offering:
            return False
        self._offering = True
        try:
            return not self._fenced and self._offer(envelope, actor, body)
        finally:
            self._offering = False

    def _offer(self, envelope: ChannelEnvelope, actor: str, body: NativeBody) -> bool:
        """Accept only human ingress and an already normalized semantic body."""
        event = envelope.event
        selection = isinstance(body, tuple) and len(body) == 4 and body[0] in ("interaction", "model_confirmation", "cache_notice", "reset_confirmation", "model_menu", "control_panel")
        if selection:
            if (not self.interactive or event.event_kind != EventKind.INTERACTION_RESULT
                    or (body[0] == "model_menu" and (not self._model_menu or body[3] is not None))
                    or (body[0] == "control_panel" and (not self._control_panel or body[3] is not None))
                    or (body[0] == "reset_confirmation" and (not self._reset_confirmation or body[3] is not None))
                    or (body[0] == "model_confirmation" and (not self._model_confirmation or body[3] is not None))
                    or (body[0] == "cache_notice" and (not self._cache_notice or body[3] is not None))
                    or not isinstance(body[1], str) or not isinstance(body[2], str)
                    or not 0 < len(body[1]) <= 256 or not 0 < len(body[2]) <= 256
                    or "\0" in body[1] or "\0" in body[2]
                    or (body[3] is not None and (not isinstance(body[3], str) or "\0" in body[3]
                                                 or len(body[3].encode("utf-8")) > 1024 * 1024))):
                return False
        elif event.event_kind != EventKind.USER_MESSAGE:
            return False
        request = event.correlation_id or event.event_id
        if (
            self._closed
            or self._failed
            or envelope.endpoint.endpoint_id != self.endpoint_id
            or envelope.response_handle.endpoint_id != self.endpoint_id
            or event.source_kind != SourceKind.CHANNEL
            or envelope.slash_input is not None
            or not actor
            or not request
            or request in self._routes
            or len(self._routes) >= self.CAPACITY
            or self._next_route >= 1 << 64
        ):
            return False
        # Detach the provider's exact reply facts once. Later mutation of
        # the ingress envelope must not change either rendering or storage.
        handle = ResponseHandle(self.endpoint_id, deepcopy(envelope.response_handle.reply_target))
        target = json.dumps(handle.reply_target, ensure_ascii=False, allow_nan=False, separators=(",", ":"))
        token = self._next_route
        self._next_route += 1
        self._routes[request] = (handle, token, target, actor)
        self._input.append((actor, request, token, body))
        self._wake()
        return True

    def provider_failed(self) -> None:
        """Wake the Native observer; no additional ingress can be admitted."""
        self._failed = True
        self._wake()

    def take_input(self) -> NativeInput | None:
        if self._failed:
            raise RuntimeError("physical provider lane failed")
        if not self._input:
            return None
        item = self._input.popleft()
        actor, request, _, body = item
        if self.selection_ack and isinstance(body, tuple) and len(body) == 4 and isinstance(body[0], str):
            tag, identity, choice, _ = body
            self._selections[request] = (actor, tag, identity, choice)
        return item

    def accept_selection(self, request: str, token: int) -> bool:
        """A one-way admission ACK. The terminal result still owns the reply route."""
        route = self._routes.get(request)
        if self._closed or self._failed or route is None or type(token) is not int or route[1] != token:
            return False
        selection = self._selections.pop(request, None)
        if selection is None:
            return False
        actor, tag, identity, choice = selection
        if tag == "cache_notice":
            card = self._cache_routes.get(identity)
            if card is None or card.withdraw_pending or card.route.actor != actor or choice not in card.choices:
                return False
            self._cache_routes.pop(identity)
        return self._admit((0, request, token, (("selection_ack", identity),), 0, "selection_ack")) == 0

    def route_snapshot(self, request: str, token: int, remember: bool = False) -> str | None:
        """Only the exact live route may export its existing durable metadata."""
        route = self._routes.get(request)
        if self._closed or self._failed or route is None or type(token) is not int or route[1] != token:
            return None
        # Remember only an exact provider-owned snapshot selected by Native,
        # not the latest merely buffered ingress. Keep one bounded handle
        # after terminal delivery, and never reconstruct it from JSON.
        if (self._sleep_notice or self._cache_notice) and remember is True:
            observed = _ObservedRoute(request, token, route[2], deepcopy(route[0]), route[3])
            if self._observed != observed:
                self._hot_result_admitted = False
            self._observed = observed
        return route[2]

    def submit_task_notice(self, ticket: int, scope: str, target: str, delivery_id: str, content: str | TaskFile | tuple[str, str]) -> int:
        if (not self._task_notice or self._closed or self._failed or type(ticket) is not int
                or not 0 < ticket < 1 << 64 or not _opaque(delivery_id)
                or not all(isinstance(v, str) and v and "\0" not in v for v in (scope, target))):
            return -1
        if isinstance(content, tuple) and len(content) == 2:
            if (not self._task_card or content[0] not in ("open", "resolve", "memory") or not isinstance(content[1], str)
                    or not content[1] or "\0" in content[1] or len(content[1].encode()) > 1024 * 1024):
                return -1
        elif isinstance(content, tuple):
            if (not self._task_attachment or len(content) != 5 or not content[0] or not content[1]
                    or not all(isinstance(v, str) and "\0" not in v for v in content)
                    or len(content[4]) != 64):
                return -1
        elif not isinstance(content, str) or not content or "\0" in content:
            return -1
        try:
            facts = json.loads(target)
        except (ValueError, RecursionError):
            return -1
        if not isinstance(facts, dict):
            return -1
        return self._admit(_TaskNotice(ticket, scope, ResponseHandle(self.endpoint_id, facts), delivery_id, content))

    def submit_sleep_notice(self, ticket: int, request: str, target: str) -> int:
        observed = self._observed
        if (not self._sleep_notice or self._closed or self._failed
                or observed is None or observed.request != request or observed.target != target
                or type(ticket) is not int or not 0 < ticket < (1 << 64)):
            return -1
        return self._admit(_SleepNotice(ticket, request, observed.token, target))

    def submit_cache_notice(self, ticket: int, request: str, target: str, projection: CacheNoticeProjection) -> int:
        if (not self._cache_notice or self._closed or self._failed
                or type(ticket) is not int or not 0 < ticket < (1 << 64) or not valid_cache_projection(projection)):
            return -1
        identity = projection[1]
        if projection[0] == "result":
            route = self._observed
            if (not self._cache_hot_result or route is None or route.request != request or route.target != target or self._hot_result_admitted):
                return -1
            code = self._admit(_CacheNotice(ticket, route, projection))
            if code == 0:
                self._hot_result_admitted = True
            return code
        if projection[0] == "show":
            route = self._observed
            if (route is None or route.request != request or route.target != target
                    or identity in self._cache_routes or len(self._cache_routes) >= self.CAPACITY):
                return -1
            retained = _CacheRoute(route, (projection[2], projection[3], projection[4]))
            self._cache_routes[identity] = retained
            code = self._admit(_CacheNotice(ticket, route, projection))
            if code:
                self._cache_routes.pop(identity, None)
            return code
        existing = self._cache_routes.get(identity)
        if (existing is None or existing.withdraw_pending
                or existing.route.request != request or existing.route.target != target):
            return -1
        existing.withdraw_pending = True
        code = self._admit(_CacheNotice(ticket, existing.route, projection))
        if code:
            self._cache_routes.pop(identity, None)
        return code

    def echo_target(self, token: int) -> ResponseHandle | None:
        """Resolve one mount-local, never reused token on the provider loop."""
        if self._closed or self._failed:
            return None
        for handle, current, _, _ in tuple(self._routes.values()):
            if current == token:
                return deepcopy(handle)
        return None

    def submit(self, presentation: NativePresentation) -> int:
        _, request, token, _, _, kind = presentation
        route = self._routes.get(request)
        if (self._closed or self._failed or route is None or type(token) is not int
                or route[1] != token or kind not in ("terminal", "preview")):
            return -1
        return self._admit(presentation)

    def _admit(self, presentation: NativePresentation | _SleepNotice | _CacheNotice | _TaskNotice) -> int:
        # UI acknowledgements are bounded by the live input routes. They
        # never spend a terminal credit or create a receipt for ticket zero.
        credit = not isinstance(presentation, tuple) or presentation[5] != "selection_ack"
        if credit and self._outstanding >= self.CAPACITY:
            return 1
        entry = (time.monotonic() + self.DELIVERY_SECONDS, presentation)
        self._output.append(entry)
        if credit:
            self._outstanding += 1
        # Wake the real provider's own lane, not a native turn callback.
        try:
            self._notify_output()
        except Exception as error:
            # The single producer owns the last append until the provider
            # consumes it. Never claim not-admitted after the effect escaped.
            logging.getLogger(__name__).error("Physical output wake failed: %s", type(error).__name__)
            try:
                # Exact ticket values are unique; deque.remove performs
                # one bounded removal, not a check/pop across bytecodes.
                self._output.remove(entry)
            except ValueError:
                pass  # already taken: admission is not known absent
            else:
                if credit:
                    self._outstanding -= 1
                return -1
        return 0

    def take_receipt(self) -> NativeReceipt | None:
        if self._receipts:
            value = self._receipts.popleft()
            self._outstanding -= 1
            return value
        if self._failed:
            raise RuntimeError("physical provider lane failed")
        return None

    @property
    def has_output(self) -> bool:
        return bool(self._output)

    async def render_one(self, render: Callable[[ResponseHandle, tuple[NativeFrame, ...], str], Awaitable[None]]) -> bool:
        """Run at most one physical presentation on the provider's lane."""
        if self._closed or not self._output:
            return False
        deadline, presentation = self._output.popleft()
        request: str | None
        frames: tuple[NativeFrame, ...]
        if isinstance(presentation, _TaskNotice):
            ticket = presentation.ticket
            handle = presentation.handle
            if isinstance(presentation.content, tuple):
                kind = "task_card" if len(presentation.content) == 2 else "task_attachment"
                frames = ((kind, presentation.scope, presentation.delivery_id, *presentation.content),)
            else:
                kind = "task_notice"
                frames = ((kind, presentation.scope, presentation.delivery_id, presentation.content),)
            extent = 1
            request = None
        elif isinstance(presentation, _CacheNotice) and presentation.projection[0] == "result":
            result_projection = presentation.projection
            if self._observed != presentation.route or self._failed:
                self._receipts.append((presentation.ticket, 1, 0))
                self._wake()
                return True
            _, identity, outcome, proposal, unconfirmed = result_projection
            handle = deepcopy(presentation.route.handle)
            frames = (("cache_hot_result", identity, outcome, proposal or "", "1" if unconfirmed else "0"),)
            ticket = presentation.ticket
            extent = 1
            kind = "cache_hot_result"
            request = None
        elif isinstance(presentation, _CacheNotice):
            projection = presentation.projection
            identity = projection[1]
            retained = self._cache_routes.get(identity)
            if retained is None or retained.route != presentation.route or self._failed:
                self._receipts.append((presentation.ticket, 1, 0))
                self._wake()
                return True
            withdrawing = projection[0] == "withdraw"
            if not withdrawing and self._observed != retained.route:
                # No physical show started. The matching withdrawal can
                # prove absence without issuing any provider message.
                self._receipts.append((presentation.ticket, 1, 0))
                self._wake()
                return True
            if withdrawing and not retained.started:
                self._cache_routes.pop(identity)
                self._receipts.append((presentation.ticket, 0, 1))
                self._wake()
                return True
            if not withdrawing:
                retained.started = True
            handle = deepcopy(retained.route.handle)
            frames = (("cache_notice", *map(str, projection[1:])),) if not withdrawing else (("cache_notice_withdraw", identity),)
            ticket = presentation.ticket
            extent = 1  # one exact detached physical operation, not bytes
            kind = "cache_notice_withdraw" if withdrawing else "cache_notice"
            request = None
        elif isinstance(presentation, _SleepNotice):
            observed = self._observed
            ticket = presentation.ticket
            if (observed is None or observed.request != presentation.request
                    or observed.token != presentation.token or observed.target != presentation.target
                    or self._failed):
                self._receipts.append((ticket, 1, 0))
                self._wake()
                return True
            # No live reply token is fabricated or retired. The provider
            # opted in to an independent fixed maintenance presentation.
            handle = deepcopy(observed.handle)
            frames = (("text", SLEEP_NOTICE_TEXT),)
            extent = SLEEP_NOTICE_EXTENT
            kind = "maintenance"
            request = None
        else:
            ticket, request, token, frames, extent, kind = presentation
        route = self._routes.get(request) if request is not None else None
        if request is not None and (route is None or route[1] != token):
            # A delayed value must not be rendered against a replacement
            # request even if the provider reuses its correlation id.
            if kind == "selection_ack":
                logging.getLogger(__name__).warning("Selection ACK route already retired")
                return True
            self._receipts.append((ticket, 1, 0))
            self._wake()
            return True
        if request is not None:
            assert route is not None
            handle = route[0]
        self._inflight += 1
        started = False
        try:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError("expired in physical queue")
            async with asyncio.timeout(remaining):
                started = True
                await render(handle, frames, kind)
        except Exception as error:
            # A failed effect is not an accepted delivery. Keep the diagnostic
            # type local to the provider; do not send raw exception text to the model.
            logging.getLogger(__name__).error(
                "Physical presentation failed: %s kind=%s started=%s", type(error).__name__, kind, started,
            )
            # Losing a provider response after submission must never
            # authorize an automatic second send of a task notification.
            ambiguous = started and isinstance(presentation, _TaskNotice) and not isinstance(error, TaskRouteRefused)
            receipt = (ticket, 2 if ambiguous else 1, 0)
        except BaseException:
            # Cancellation/owner failure cannot prove physical completion.
            # Keep the accepted ticket unresolved; the native deadline
            # and hub-retirement contract own its failure disposition.
            self._inflight -= 1
            self.provider_failed()
            raise
        else:
            receipt = (ticket, 0, extent)
        if isinstance(presentation, _CacheNotice) and presentation.projection[0] == "withdraw":
            # The receipt retains the failure, not a live interaction route.
            self._cache_routes.pop(presentation.projection[1], None)
        if kind == "terminal" and request is not None:
            self._selections.pop(request, None)
            self._routes.pop(request, None)
        self._inflight -= 1
        if kind == "selection_ack":
            return True
        self._receipts.append(receipt)
        self._wake()
        return True

    @property
    def closed(self) -> bool:
        return self._closed

    def close(self) -> bool:
        if self._closed or self._inflight:
            return False
        self._closed = True
        clean = not self._failed and not self._outstanding and not self._output and not self._receipts and not self._inflight and not self._cache_routes
        self._input.clear()
        self._output.clear()
        self._receipts.clear()
        self._routes.clear()
        self._selections.clear()
        self._observed = None
        self._cache_routes.clear()
        descriptors = (self._read, self._write)
        self._read = self._write = -1
        for fd in descriptors:
            if fd >= 0:
                try:
                    os.close(fd)
                except OSError as error:
                    clean = False
                    logging.getLogger(__name__).error("Physical pipe cleanup failed: %s", type(error).__name__)
        return clean
