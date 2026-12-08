"""Detached delivery receipt shared by legacy and native hub storage."""
from __future__ import annotations

import time
from dataclasses import dataclass, field
from enum import StrEnum
from typing import Literal

from pal.channel.contracts import QueuedAttachment, QueuedReply, QueuedStatus, QueuedStreamUpdate

ENDPOINT_HUB_BUFFER_MAX_ITEMS = 1024
ENDPOINT_HUB_BUFFER_MAX_TEXT_BYTES = 4 * 1024 * 1024
DeliveryKind = Literal["reply", "stream", "status", "attachment"]
DeliveryItem = QueuedReply | QueuedStreamUpdate | QueuedStatus | QueuedAttachment

class FallbackReplyKind(StrEnum):
    FORWARDED = "forwarded"
    DELIVERED = "delivered"
    RETRY = "retry"
    PERMANENT_FAILURE = "permanent_failure"


@dataclass(frozen=True)
class FallbackReplyOutcome:
    kind: FallbackReplyKind
    reason: str = ""


@dataclass(frozen=True)
class BufferedChannelDelivery:
    sequence: int
    delivery_kind: DeliveryKind
    delivery_id: str
    item: DeliveryItem
    queued_at: float = field(default_factory=time.monotonic)
    # A native slot supplies the exact accounted bytes. The legacy oracle
    # keeps its original calculation from the provider DTO.
    accounted_bytes: int | None = field(default=None, compare=False, repr=False)
    native_slot_version: int = field(default=0, compare=False, repr=False)
    native_claim_ticket: int = field(default=0, compare=False, repr=False)

    @property
    def text_bytes(self) -> int:
        if self.accounted_bytes is not None:
            return self.accounted_bytes
        item = self.item
        if isinstance(item, QueuedReply):
            return len(item.text.encode("utf-8"))
        if isinstance(item, QueuedStreamUpdate):
            update = item.update
            return len(update.text.encode("utf-8")) + len(update.reasoning_text.encode("utf-8"))
        if isinstance(item, QueuedStatus):
            return len(str(item.payload).encode("utf-8"))
        return 0
