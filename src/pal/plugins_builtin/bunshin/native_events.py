"""One Manager event loan per owned tool attachment. Native owns physical I/O."""
from __future__ import annotations

from collections import deque
from dataclasses import dataclass
import json
import logging
import socket
from typing import Any
from uuid import uuid4

from pal.bunshin.capabilities import BunshinManagerProvider
from pal.bunshin.event_contracts import delivery_payload, terminal_has_user_actions, terminal_is_control_only
from pal.execution.native_tool_facet import FacetTaskEvents, TaskAttachment, TaskEventPacket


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
    if kind not in {"workflow_terminal", "standalone_review_completed"} or (body.get("attachments") and kind != "workflow_terminal"):
        return False
    files = body.get("attachments") or []
    if not isinstance(files, list) or any(not isinstance(item, dict) or not item.get("path") for item in files):
        return False
    route = body.get("route") or {}
    return bool(route.get("channel_kind") in {"socket", "telegram"} and route.get("endpoint_id") and
                route.get("control_scope_key") and route.get("reply_target"))


@dataclass
class _Delivery:
    event: dict[str, Any]
    parts: deque[tuple[str, TaskEventPacket]]

    @property
    def packet(self) -> TaskEventPacket:
        return self.parts[0][1]


class NativeTaskEvents:
    def __init__(self, owner: BunshinManagerProvider):
        self.owner = owner
        self.claim: _Delivery | None = None
        self.pending_ack: dict[str, _Delivery] = {}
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
        if self.pending_ack:
            raise RuntimeError("unconfirmed Manager part ACK during detach")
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
            pending = self.pending_ack.get(event["delivery_id"])
            if pending is not None:
                return self._confirm(pending)
            if event["delivery_id"] in self.uncertain:
                return self._uncertain(event)
            if terminal_is_control_only(event["event_kind"], event):
                return ADVANCED if self.owner.settle_event(event, accepted=True) else RETRY
            completed = self.owner.delivered_event_parts(event)
            route = event["route"]
            target = json.dumps(route["reply_target"], ensure_ascii=False, allow_nan=False)
            common = event["delivery_id"], route["endpoint_id"], route["channel_kind"], target, route["control_scope_key"]
            if not all(isinstance(v, str) and v and "\0" not in v and len(v.encode()) <= 16 * 1024 * 1024 for v in common):
                raise ValueError("invalid notification fields")
            parts: deque[tuple[str, TaskEventPacket]] = deque()

            def append(key: str, content: str | TaskAttachment) -> None:
                parts.append((key, (uuid4().hex, common[0], content, common[1], common[2], common[3], common[4])))

            for index, item in enumerate(event.get("attachments") or []):
                key = f"attachment:{index}"
                if key in completed:
                    continue
                path = item["path"]
                name = item.get("file_name") or path.rsplit("/", 1)[-1]
                mime = item.get("mime_type") or "application/octet-stream"
                caption = item.get("caption") or ""
                if (not all(isinstance(v, str) and "\0" not in v and len(v.encode()) <= 65536 for v in (path, name, mime, caption))
                        or name in {".", ".."} or "/" in name or "\\" in name):
                    raise ValueError("invalid task attachment")
                append(key, (path, name, mime, caption, self.owner.verified_delivery_digest(path)))
            if "primary" not in completed:
                text = str(event.get("summary") or event.get("status") or "Bunshin workflow completed.")
                if "\0" in text or len(text.encode()) > 16 * 1024 * 1024:
                    raise ValueError("invalid task summary")
                append("primary", text)
            if not parts:
                return ADVANCED if self.owner.settle_event(event, accepted=True) else RETRY
            if event.get("background_handoff") and not self.owner.begin_background_delivery(event):
                return ADVANCED
            self.claim = _Delivery(event, parts)
            return self.claim.packet
        except Exception as exc:
            logging.getLogger(__name__).error("Manager notification preparation failed (%s)", type(exc).__name__)
            self.owner.release_event_claim(event)
            return RETRY

    def settle(self, token: str, disposition: int) -> int | TaskEventPacket:
        delivery = self.claim
        if delivery is None or token != delivery.packet[0] or disposition not in (ACCEPTED, REFUSED, UNCERTAIN):
            return FAILED
        self.claim = None
        if disposition == REFUSED:
            self.owner.settle_event(delivery.event, accepted=False, error="channel declined notification")
            return RETRY
        if disposition == UNCERTAIN:
            return self._uncertain(delivery.event)
        return self._confirm(delivery)

    def _confirm(self, delivery: _Delivery) -> int | TaskEventPacket:
        # The physical effect is complete. A lost RPC response must retry
        # only this receipt, keeping the same route and background loan.
        identity = delivery.event["delivery_id"]
        key, _ = delivery.parts[0]
        try:
            confirmed = self.owner.settle_event_part(delivery.event, key)
        except Exception as exc:
            logging.getLogger(__name__).error("Manager notification part ACK failed (%s)", type(exc).__name__)
            confirmed = False
        if not confirmed:
            self.pending_ack[identity] = delivery
            self.owner.release_event_claim(delivery.event)
            return RETRY
        self.pending_ack.pop(identity, None)
        delivery.parts.popleft()
        if delivery.parts:
            self.claim = delivery
            return delivery.packet
        return ADVANCED if self.owner.settle_event(delivery.event, accepted=True) else RETRY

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
