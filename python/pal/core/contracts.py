from __future__ import annotations

from dataclasses import dataclass, field
from datetime import datetime, timezone
from typing import Any

from pal.control.contracts import ControlDelivery, ControlRoute
from pal.foundation import utc_now


@dataclass
class PendingControlRequest:
    request_id: str
    request_kind: str
    control_scope_key: str
    route: ControlRoute
    created_at: str = field(default_factory=utc_now)
    expires_at: datetime = field(default_factory=lambda: datetime.now(timezone.utc))
    payload: dict[str, Any] = field(default_factory=dict)
    expired_delivery: ControlDelivery | None = None
    context_sensitive: bool = False
    executing: bool = False

    @property
    def expired(self) -> bool:
        return datetime.now(timezone.utc) >= self.expires_at
