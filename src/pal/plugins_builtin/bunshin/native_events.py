"""One Manager event loan per owned tool attachment. Native owns physical I/O."""
from __future__ import annotations

import json
import logging
import socket
from typing import Any
from uuid import uuid4

from pal.bunshin.capabilities import BunshinManagerProvider
from pal.bunshin.event_contracts import delivery_payload, terminal_has_user_actions, terminal_is_control_only
from pal.execution.native_tool_facet import FacetTaskEvents, TaskEventPacket


# Portal task_event.hpp values. Admission alone is never an accepted disposition.
EMPTY, ADVANCED, RETRY, FAILED = range(4)
ACCEPTED, REFUSED, UNCERTAIN = range(1, 4)


def _eligible(event: dict[str, Any]) -> bool:
    body = event.get("payload") or {}
    kind = event.get("event_kind")
    if not event.get("delivery_id") or terminal_has_user_actions(body):
        return False
    if terminal_is_control_only(kind, body):
        return True
    if kind not in {"workflow_terminal", "standalone_review_completed"} or body.get("attachments"):
        return False
    route = body.get("route") or {}
    return bool(route.get("channel_kind") in {"socket", "telegram"} and route.get("endpoint_id") and
                route.get("control_scope_key") and route.get("reply_target"))


class NativeTaskEvents:
    def __init__(self, owner: BunshinManagerProvider):
        self.owner = owner
        self.claim: tuple[str, dict[str, Any]] | None = None
        self.uncertain: set[str] = set()
        self.reader, self.writer = socket.socketpair()
        self.reader.setblocking(False)
        self.writer.setblocking(False)
        self.port = FacetTaskEvents(self.reader.fileno(), self.take, self.settle)
        owner.event_notify = self.notify
        self.notify()  # include backlog already received during attachment

    def notify(self) -> None:
        try:
            self.writer.send(b"!")
        except BlockingIOError:
            pass  # an unread wake already exists

    def close(self) -> None:
        self.owner.event_notify = None
        self.writer.close()
        self.reader.close()
        if self.claim is not None:
            raise RuntimeError("unsettled Manager event during detach")

    def take(self) -> int | TaskEventPacket:
        if self.claim is not None:
            return FAILED
        try:
            self.reader.recv(65536)
        except BlockingIOError:
            pass
        try:
            rows = self.owner.drain_events_sync(limit=1, eligible=_eligible)["events"]
        except Exception as exc:
            logging.getLogger(__name__).error("Manager event drain failed (%s)", type(exc).__name__)
            return RETRY
        if not rows:
            return EMPTY
        event = delivery_payload(rows[0])
        try:
            if event["delivery_id"] in self.uncertain:
                return self._uncertain(event)
            if terminal_is_control_only(event["event_kind"], event):
                return ADVANCED if self.owner.settle_event(event, accepted=True) else RETRY
            if "primary" in self.owner.delivered_event_parts(event):
                return ADVANCED if self.owner.settle_event(event, accepted=True) else RETRY
            route = event["route"]
            text = str(event.get("summary") or event.get("status") or "Bunshin workflow completed.")
            token = uuid4().hex
            packet = (token, event["delivery_id"], text, route["endpoint_id"], route["channel_kind"],
                      json.dumps(route["reply_target"], ensure_ascii=False, allow_nan=False), route["control_scope_key"])
            if not all(isinstance(v, str) and v and "\0" not in v and len(v.encode()) <= 16 * 1024 * 1024 for v in packet):
                raise ValueError("invalid notification fields")
            if event.get("background_handoff") and not self.owner.begin_background_delivery(event):
                return ADVANCED
            self.claim = token, event
            return packet
        except Exception as exc:
            logging.getLogger(__name__).error("Manager notification preparation failed (%s)", type(exc).__name__)
            self.owner.release_event_claim(event)
            return RETRY

    def settle(self, token: str, disposition: int) -> int:
        if self.claim is None or token != self.claim[0] or disposition not in (ACCEPTED, REFUSED, UNCERTAIN):
            return FAILED
        _, event = self.claim
        self.claim = None
        if disposition == REFUSED:
            self.owner.settle_event(event, accepted=False, error="channel declined notification")
            return RETRY
        if disposition == UNCERTAIN:
            return self._uncertain(event)
        try:
            if self.owner.settle_event_part(event, "primary"):
                return ADVANCED if self.owner.settle_event(event, accepted=True) else RETRY
        except Exception as exc:
            logging.getLogger(__name__).error("Manager notification part ACK failed (%s)", type(exc).__name__)
        self.owner.release_event_claim(event)
        return RETRY

    def _uncertain(self, event: dict[str, Any]) -> int:
        key = event["delivery_id"]
        self.uncertain.add(key)
        try:
            self.owner.mark_delivery_uncertain(event, background=bool(event.get("background_handoff")))
        except Exception as exc:
            logging.getLogger(__name__).error("Manager uncertainty receipt failed (%s)", type(exc).__name__)
            return RETRY
        self.uncertain.discard(key)
        return ADVANCED
