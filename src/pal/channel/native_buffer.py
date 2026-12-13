"""Native ordered hub storage; provider-specific DTOs are opaque payloads."""
from __future__ import annotations

import time
from collections.abc import Iterator, Sequence
from dataclasses import replace
from typing import Callable, Protocol, TypeVar, cast, overload

from pal.channel.contracts import (
    ChannelStreamUpdate, QueuedAttachment, QueuedReply, QueuedStatus, QueuedStreamUpdate, ResponseHandle,
)
from pal.channel.delivery_buffer import (
    BufferedChannelDelivery, DeliveryItem, DeliveryKind, FallbackReplyKind, FallbackReplyOutcome,
    ENDPOINT_HUB_BUFFER_MAX_ITEMS, ENDPOINT_HUB_BUFFER_MAX_TEXT_BYTES,
)
from pal.foundation.native_contracts import bind_native_factory
from pal.channel.lifecycle import EndpointHubInvariantError
from pal.shared import ChannelStreamUpdateKind

_KINDS: tuple[DeliveryKind, ...] = ("reply", "stream", "status", "attachment")
Stats = tuple[int, int, int, int, bool]
SlotInput = tuple[int, int, str, str, str, float, str, str, int, int, bool]
SlotValue = tuple[int, int, int, int, str, str, str, float, str, str, int, int, bool, bool, int]
Mutation = tuple[int, Stats, tuple[int, ...]]
View = tuple[int, Stats, tuple[SlotValue, ...]]
ClaimReceipt = tuple[int, Stats, int, SlotValue | None]


class _BufferPort(Protocol):
    def tail(self) -> tuple[int, Stats, int]: ...
    def peek(self, index: int) -> View: ...
    def snapshot(self) -> View: ...
    def append(self, value: tuple[int, SlotInput, bool, bool]) -> Mutation: ...
    def claim(self, revision: int) -> ClaimReceipt: ...
    def settle(self, value: tuple[int, bool]) -> Mutation: ...
    def retry(self, value: tuple[int, float]) -> Mutation: ...
    def observe_failure(self, value: tuple[str, str, float, float, bool]) -> tuple[int, bool]: ...
    def forget_failure(self, reply_id: str) -> tuple[int, bool]: ...
    def drain(self, revision: int) -> Mutation: ...
    def pop(self, value: tuple[int, int, int]) -> Mutation: ...
    def discard_streams(self, value: tuple[int, tuple[int, ...]]) -> Mutation: ...
    def reset_pressure(self, revision: int) -> Mutation: ...


class _Module(Protocol):
    def ChannelDeliveryBuffer(self, version: int, limits: tuple[int, int, bool]) -> _BufferPort: ...


BufferFactory = Callable[[int, tuple[int, int, bool]], _BufferPort]


def _bind_buffer_factory(module: object) -> BufferFactory:
    native = cast(_Module, module)
    return bind_native_factory(lambda: ((), native.ChannelDeliveryBuffer), (),
                               "native channel delivery buffer owner contract unavailable")


def _check(code: int) -> None:
    if code:
        reason = {1: "invalid", 2: "stale", 3: "empty", 4: "overflow", 5: "foreign owner", 6: "busy"}.get(code, "unknown")
        raise EndpointHubInvariantError(f"native delivery buffer refused: {reason} (code={code})")


class NativeDeliveryBuffer(Sequence[BufferedChannelDelivery]):
    """Only the native owner holds the sequence and presentation text.

    Each native payload ticket indexes a provider-owned DTO whose text has
    been detached. The facade supplies opaque equality facts (not decisions
    about merging/retention); native receipts release the exact payloads.
    """

    def __init__(self, module: object, *, limits: tuple[int, int] = (
            ENDPOINT_HUB_BUFFER_MAX_ITEMS, ENDPOINT_HUB_BUFFER_MAX_TEXT_BYTES),
            coalesce: bool = True, _factory: BufferFactory | None = None) -> None:
        factory = _bind_buffer_factory(module) if _factory is None else _factory
        self._owner = factory(1, (*limits, coalesce))
        self._coalesce = coalesce
        self._payloads: dict[int, DeliveryItem] = {}
        self._faulted = False
        self._claim_ticket = 0
        self._claim_identity: tuple[int, int] | None = None
        code, self._stats, tail = self._owner.tail()
        _check(code)
        if tail or self._stats != (0, 1, 0, 0, False):
            raise EndpointHubInvariantError("native delivery buffer did not start empty")

    def _ensure_live(self) -> None:
        if self._faulted:
            raise EndpointHubInvariantError("native delivery buffer has an unresolved mutation receipt")

    @property
    def stats(self) -> Stats:
        self._ensure_live()
        return self._stats

    def __len__(self) -> int:
        return self.stats[2]

    def _view(self, value: View) -> tuple[SlotValue, ...]:
        self._ensure_live()
        code, stats, rows = value
        _check(code)
        if stats != self._stats:
            self._faulted = True
            raise EndpointHubInvariantError("native delivery buffer observation diverged")
        return rows

    def _payload(self, token: int) -> DeliveryItem:
        item = self._payloads.get(token)
        if item is None:
            raise EndpointHubInvariantError("native delivery buffer has no exact payload")
        return item

    def _materialize(self, slot: SlotValue) -> BufferedChannelDelivery:
        sequence, token, version, kind, delivery_id, item_id, subtype, at, text, reasoning, opaque, attempts, tool, merged, count = slot
        if not 0 <= kind < len(_KINDS):
            raise EndpointHubInvariantError("native delivery buffer returned an invalid kind")
        item = self._payload(token)
        if kind == 0 and isinstance(item, QueuedReply) and item.reply_id == item_id:
            item = replace(item, text=text, attempts=attempts)
        elif kind == 1 and isinstance(item, QueuedStreamUpdate) and item.update_id == item_id:
            if merged:
                update = ChannelStreamUpdate(kind=ChannelStreamUpdateKind.TEXT_DELTA, text=text, reasoning_text=reasoning)
            else:
                update = replace(item.update, text=text, reasoning_text=reasoning)
            item = replace(item, update=update, attempts=attempts)
        elif kind == 2 and isinstance(item, QueuedStatus) and item.status_id == item_id:
            pass
        elif kind == 3 and isinstance(item, QueuedAttachment) and item.attachment_id == item_id:
            pass
        else:
            raise EndpointHubInvariantError("native delivery buffer payload kind or identity diverged")
        return BufferedChannelDelivery(sequence, _KINDS[kind], delivery_id, item, at, count, version)

    @overload
    def __getitem__(self, index: int) -> BufferedChannelDelivery: ...
    @overload
    def __getitem__(self, index: slice) -> Sequence[BufferedChannelDelivery]: ...
    def __getitem__(self, index: int | slice) -> BufferedChannelDelivery | Sequence[BufferedChannelDelivery]:
        if isinstance(index, slice):
            return tuple(self)[index]
        if index < 0:
            index += len(self)
        if not 0 <= index < len(self):
            raise IndexError(index)
        rows = self._view(self._owner.peek(index))
        if len(rows) != 1:
            raise EndpointHubInvariantError("native delivery buffer omitted a slot")
        return self._materialize(rows[0])

    def __iter__(self) -> Iterator[BufferedChannelDelivery]:
        rows = self._view(self._owner.snapshot())
        if len(rows) != len(self):
            raise EndpointHubInvariantError("native delivery buffer snapshot extent changed")
        return iter(tuple(self._materialize(row) for row in rows))

    def _unchanged(self, before: Stats) -> bool:
        try:
            code, observed, _ = self._owner.tail()
            return code == 0 and observed == before
        except BaseException:
            return False

    def _mutation(self, call: Callable[[], Mutation]) -> None:
        self._ensure_live()
        before = self._stats
        try:
            receipt = call()
        except BaseException as error:
            if not self._unchanged(before):
                self._faulted = True
                error.add_note("native delivery buffer mutation extent is unresolved; payloads retained")
            raise
        self._accept(receipt)

    def _accept(self, receipt: Mutation) -> None:
        code, stats, retired = receipt
        if code and code != 5 and stats != self._stats:
            self._faulted = True
        _check(code)
        if len(set(retired)) != len(retired) or any(token not in self._payloads for token in retired):
            self._faulted = True
            raise EndpointHubInvariantError("native delivery buffer retirement receipt diverged")
        if stats[2] != len(self._payloads) - len(retired):
            self._faulted = True
            raise EndpointHubInvariantError("native delivery buffer payload membership diverged")
        # Retain the retired DTOs until the complete facade projection is
        # consistent, even if their finalizers call back into the language.
        released = tuple(self._payloads[token] for token in retired)
        for token in retired:
            del self._payloads[token]
        self._stats = stats
        del released

    def append(self, kind: DeliveryKind, delivery_id: str, item: DeliveryItem) -> None:
        self._ensure_live()
        code, stats, tail = self._owner.tail()
        _check(code)
        if stats != self._stats:
            self._faulted = True
            raise EndpointHubInvariantError("native delivery buffer tail changed")
        token = stats[1]
        same_response = same_owner = False
        previous = self._payload(tail) if tail else None
        text = reasoning = subtype = ""
        opaque = 0
        tool = False
        if kind == "reply" and isinstance(item, QueuedReply):
            item_id, text = item.reply_id, item.text
            payload: DeliveryItem = replace(item, text="")
        elif kind == "stream" and isinstance(item, QueuedStreamUpdate):
            item_id, subtype = item.update_id, item.update.kind.value
            text, reasoning, tool = item.update.text, item.update.reasoning_text, item.update.tool_call is not None
            payload = replace(item, update=replace(item.update, text="", reasoning_text=""))
            if self._coalesce and isinstance(previous, QueuedStreamUpdate):
                same_response = previous.response_handle == item.response_handle
        elif kind == "status" and isinstance(item, QueuedStatus):
            item_id, subtype, opaque = item.status_id, item.kind, len(str(item.payload).encode("utf-8"))
            payload = item
            if self._coalesce and isinstance(previous, QueuedStatus):
                same_response = previous.response_handle == item.response_handle
                if same_response and previous.kind == item.kind and item.kind in {"typing_start", "working_stop"}:
                    same_owner = ((previous.payload.get("typing_owner") or previous.payload.get("turn_id"))
                                  == (item.payload.get("typing_owner") or item.payload.get("turn_id")))
        elif kind == "attachment" and isinstance(item, QueuedAttachment):
            item_id, payload = item.attachment_id, item
        else:
            raise EndpointHubInvariantError("delivery kind does not match its provider payload")
        if token in self._payloads:
            raise EndpointHubInvariantError("native delivery buffer append was superseded")
        row: SlotInput = (token, _KINDS.index(kind), delivery_id, item_id, subtype, time.monotonic(),
                          text, reasoning, opaque, item.attempts, tool)
        self._payloads[token] = payload
        try:
            receipt = self._owner.append((stats[0], row, same_response, same_owner))
        except BaseException as error:
            # A failed converter is not proof that native mutation was
            # absent. Only an unchanged owner receipt permits unstaging.
            if self._unchanged(stats):
                del self._payloads[token]
            else:
                self._faulted = True
                error.add_note("native delivery buffer mutation extent is unresolved; payload retained")
            raise
        if receipt[0]:
            del self._payloads[token]
        self._accept(receipt)

    def claim_head(self) -> BufferedChannelDelivery | None:
        self._ensure_live()
        if self._claim_ticket:
            # A synchronous provider callback may reenter the hub. Its
            # exact outstanding head cannot be presented a second time.
            return None
        before = self._stats
        try:
            code, stats, ticket, row = self._owner.claim(before[0])
        except BaseException as error:
            if not self._unchanged(before):
                self._faulted = True
                error.add_note("native delivery claim extent is unresolved")
            raise
        if code == 3 and before[2] == 0 and stats == before:
            return None
        if code:
            if code != 5 and stats != before:
                self._faulted = True
            _check(code)
        if not ticket or row is None or stats[0] != before[0] + 1 or stats[1:] != before[1:]:
            self._faulted = True
            raise EndpointHubInvariantError("native delivery claim receipt diverged")
        self._stats = stats
        self._claim_ticket = ticket
        self._claim_identity = (row[0], row[2])
        try:
            return replace(self._materialize(row), native_claim_ticket=ticket)
        except BaseException:
            self._faulted = True
            raise

    def settle_head(self, expected: BufferedChannelDelivery, *, accepted: bool) -> None:
        self._ensure_live()
        if (not self._claim_ticket or expected.native_claim_ticket != self._claim_ticket
                or self._claim_identity != (expected.sequence, expected.native_slot_version)):
            raise EndpointHubInvariantError("native delivery settlement has no exact claim")
        self._mutation(lambda: self._owner.settle((expected.native_claim_ticket, accepted)))
        self._claim_ticket, self._claim_identity = 0, None

    def retry_head(self, expected: BufferedChannelDelivery) -> None:
        self._ensure_live()
        if (not self._claim_ticket or expected.native_claim_ticket != self._claim_ticket
                or self._claim_identity != (expected.sequence, expected.native_slot_version)):
            raise EndpointHubInvariantError("native delivery retry has no exact claim")
        self._mutation(lambda: self._owner.retry((expected.native_claim_ticket, time.monotonic())))
        self._claim_ticket, self._claim_identity = 0, None

    def observe_failure(self, reply_id: str, reason: str, *, observed_at: float, interval: float, permanent: bool) -> bool:
        self._ensure_live()
        code, emit = self._owner.observe_failure((reply_id, reason, observed_at, interval, permanent))
        _check(code)
        return emit

    def forget_failure(self, reply_id: str) -> None:
        self._ensure_live()
        code, _ = self._owner.forget_failure(reply_id)
        _check(code)

    def mark_unresolved_claim(self) -> None:
        if self._claim_ticket:
            self._faulted = True

    def clear(self) -> None:
        self._mutation(lambda: self._owner.drain(self._stats[0]))

    def drain(self) -> tuple[BufferedChannelDelivery, ...]:
        revision = self.stats[0]
        batch = tuple(self)
        self._mutation(lambda: self._owner.drain(revision))
        return batch

    def popleft(self, *, expected: BufferedChannelDelivery | None = None) -> BufferedChannelDelivery:
        revision = self.stats[0]
        exact = expected if expected is not None else self[0]
        self._mutation(lambda: self._owner.pop((revision, exact.sequence, exact.native_slot_version)))
        return exact

    def discard_streams(self, response_handle: ResponseHandle) -> None:
        self._ensure_live()
        revision = self._stats[0]
        rows = self._view(self._owner.snapshot())
        sequences = tuple(row[0] for row in rows if row[3] == 1
                          and self._payload(row[1]).response_handle == response_handle)
        self._mutation(lambda: self._owner.discard_streams((revision, sequences)))

    def reset_pressure(self) -> None:
        self._ensure_live()
        self._mutation(lambda: self._owner.reset_pressure(self._stats[0]))


T = TypeVar("T", bound=DeliveryItem)


class NativeFallbackQueue(Sequence[T]):
    """Uncoalesced global fallback FIFO backed by the same native owner."""

    def __init__(self, module: object, kind: DeliveryKind) -> None:
        self._kind = kind
        self._buffer = NativeDeliveryBuffer(module, coalesce=False)

    def __len__(self) -> int:
        return len(self._buffer)

    @overload
    def __getitem__(self, index: int) -> T: ...
    @overload
    def __getitem__(self, index: slice) -> Sequence[T]: ...
    def __getitem__(self, index: int | slice) -> T | Sequence[T]:
        value = self._buffer[index]
        if isinstance(index, slice):
            return tuple(cast(T, row.item) for row in cast(Sequence[BufferedChannelDelivery], value))
        return cast(T, cast(BufferedChannelDelivery, value).item)

    def __iter__(self) -> Iterator[T]:
        return iter(tuple(cast(T, row.item) for row in self._buffer))

    def append(self, item: T) -> None:
        if isinstance(item, QueuedReply):
            key = item.reply_id
        elif isinstance(item, QueuedStreamUpdate):
            key = item.update_id
        elif isinstance(item, QueuedStatus):
            key = item.status_id
        else:
            key = item.attachment_id
        self._buffer.append(self._kind, key, item)

    def popleft(self) -> T:
        return cast(T, self._buffer.popleft().item)

    def clear(self) -> None:
        self._buffer.clear()

    def drain(self) -> tuple[T, ...]:
        return tuple(cast(T, row.item) for row in self._buffer.drain())

    def discard_streams(self, response_handle: ResponseHandle) -> None:
        self._buffer.discard_streams(response_handle)

    def claim_head(self) -> BufferedChannelDelivery | None:
        return self._buffer.claim_head()

    def settle_head(self, expected: BufferedChannelDelivery, *, accepted: bool) -> None:
        self._buffer.settle_head(expected, accepted=accepted)

    def mark_unresolved_claim(self) -> None:
        self._buffer.mark_unresolved_claim()

    def observe_failure(self, reply_id: str, reason: str, *, observed_at: float, interval: float, permanent: bool) -> bool:
        return self._buffer.observe_failure(reply_id, reason, observed_at=observed_at, interval=interval, permanent=permanent)

    def forget_failure(self, reply_id: str) -> None:
        self._buffer.forget_failure(reply_id)

    def deliver_batch(self, effect: Callable[[T], FallbackReplyOutcome | None],
                      publish: Callable[[T, FallbackReplyOutcome], None] | None = None) -> None:
        # Only the original admitted extent is eligible in this callback
        # sweep; new and retried rows join the tail for a subsequent sweep.
        for _ in range(len(self)):
            delivery = self.claim_head()
            if delivery is None:
                return
            item = cast(T, delivery.item)
            settled = False
            try:
                outcome = effect(item)
                if (outcome is None) != (publish is None):
                    raise EndpointHubInvariantError("native fallback delivery omitted its outcome contract")
                if outcome is not None and not isinstance(outcome.kind, FallbackReplyKind):
                    raise EndpointHubInvariantError("native fallback reply returned an unknown disposition")
                if outcome is not None and outcome.kind is FallbackReplyKind.RETRY:
                    self._buffer.retry_head(delivery)
                else:
                    self.settle_head(delivery, accepted=True)
                settled = True
            finally:
                if not settled:
                    self.mark_unresolved_claim()
            if outcome is not None and publish is not None:
                publish(item, outcome)


def native_delivery_buffer_factory(module: object) -> Callable[[], NativeDeliveryBuffer]:
    factory = _bind_buffer_factory(module)
    return lambda: NativeDeliveryBuffer(module, _factory=factory)
