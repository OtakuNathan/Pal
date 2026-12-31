"""One Manager event loan per owned tool attachment. Native owns physical I/O."""
from __future__ import annotations

from collections import deque
from dataclasses import dataclass
import hashlib
import json
import logging
import socket
from typing import Any
from uuid import uuid4

from pal.bunshin.triage_notice import TRIAGE_PACKET, triage_notice_text
from pal.bunshin.capabilities import BunshinManagerProvider
from pal.bunshin.event_contracts import delivery_payload, terminal_has_user_actions, terminal_is_control_only
from pal.bunshin.task_cards import REQUESTS, TaskCard, card_id, task_card
from pal.execution.native_tool_facet import FacetTaskEvents, TaskAttachment, TaskCardPacket, TaskEventPacket, TaskProposalPacket, TaskSelection


# Portal task_event.hpp values. Admission alone is never an accepted disposition.
EMPTY, ADVANCED, RETRY, FAILED, RETAINED, DEFERRED = range(6)
ACCEPTED, REFUSED, UNCERTAIN = range(1, 4)


def _proposal(event: dict[str, Any]) -> TaskProposalPacket:
    # Preserve the producer's stable identity and canonical source bytes.
    # Only the native review owner normalizes drafts or stages a batch.
    def encode(value: object) -> str:
        return json.dumps(value, ensure_ascii=False, allow_nan=False, sort_keys=True, separators=(",", ":"))

    invocation = event.get("invocation_id") or event.get("run_id")
    candidates = event["memory_candidates"]
    workflow = event["workflow_id"]
    if not workflow or not event["task_id"] or not isinstance(candidates, list):
        raise ValueError("missing task proposal identity")
    identity = encode({"invocation": invocation, "workflow": workflow, "candidates": candidates})
    batch = "bunshin:" + hashlib.sha256(identity.encode()).hexdigest()
    source = {key: event[key] for key in ("task_id", "workflow_id", "invocation_id", "memory_generation_id",
                                         "memory_refs", "normalization_diagnostics") if key in event}
    source.update(source_kind="bunshin", source_label="Bunshin", source_ref=str(invocation or workflow),
                  source_dependencies=event.get("source_dependencies", {}))
    packet: TaskProposalPacket = "memory_proposal", batch, encode(candidates), encode(source)
    if any(len(part.encode()) > 16 * 1024 * 1024 for part in packet):
        raise ValueError("task proposal exceeds Portal limit")
    return packet


def _delivers_background_result(event: dict[str, Any]) -> bool:
    # A card closure can have its own delivery receipt even for a silent result.
    return bool(event.get("background_handoff")) and not terminal_is_control_only(event["event_kind"], event)


def _eligible(event: dict[str, Any]) -> bool:
    body = event.get("payload") or {}
    kind = event.get("event_kind")
    if not event.get("delivery_id") or (body.get("memory_candidates") and kind not in {"terminal", "workflow_terminal"}):
        return False
    if terminal_is_control_only(kind, body) and not terminal_has_user_actions(body):
        return True
    if (kind not in REQUESTS and kind not in {"workflow_terminal", "standalone_review_completed",
                                                "clarification_resolved", "architecture_review_resolved"}
            and not terminal_is_control_only(kind, body)):
        return False
    if body.get("attachments") and kind not in {"workflow_terminal", "architecture_review_pending"} and not terminal_is_control_only(kind, body):
        return False
    files = body.get("attachments") or []
    if not isinstance(files, list) or any(not isinstance(item, dict) or not item.get("path") for item in files):
        return False
    route = body.get("route") or {}
    return bool(route.get("channel_kind") in {"socket", "telegram"} and route.get("endpoint_id") and
                route.get("control_scope_key") and route.get("reply_target"))


@dataclass
class _Issued:
    card: TaskCard
    tokens: dict[str, int]
    delivery_id: str
    binding_version: int
    route: tuple[str, str, str]


@dataclass
class _Delivery:
    event: dict[str, Any]
    parts: deque[tuple[str, TaskEventPacket]]
    issued: _Issued | None = None

    @property
    def packet(self) -> TaskEventPacket:
        return self.parts[0][1]


class NativeTaskEvents:
    def __init__(self, owner: BunshinManagerProvider):
        self.owner = owner
        self.claim: _Delivery | None = None
        self.cards: dict[str, _Issued] = {}
        self.pending_ack: dict[str, _Delivery] = {}
        self.uncertain: set[str] = set()
        self.reader, self.writer = socket.socketpair()
        self.reader.setblocking(False)
        self.writer.setblocking(False)
        self.port = FacetTaskEvents(self.reader.fileno(), self.take, self.settle, self.select, self.take, self.receipt)
        owner.event_notify = self.notify
        self.notify()  # include backlog already received during attachment

    def receipt(self) -> tuple[str, str, str]:
        if self.claim is None:
            raise ValueError("No claimed notification")
        part, packet = self.claim.parts[0]
        event = self.claim.event
        if part == "primary" and _delivers_background_result(event) and isinstance(packet[2], str):
            return part, "", str(event["workflow_id"])
        return part, f"Workflow {event.get('workflow_id', '')} · {event['event_kind']}", ""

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
        if self.uncertain:
            raise RuntimeError("unconfirmed Manager uncertainty receipt during detach")
        if self.claim is not None:
            raise RuntimeError("unsettled Manager event during detach")

    def select(self, selection: TaskSelection) -> int:
        identity, token, value, endpoint, kind, scope = selection
        issued = self.cards.get(identity)
        if not issued or issued.route != (endpoint, kind, scope) or token not in issued.tokens:
            return REFUSED
        index = issued.tokens[token]
        try:
            issued.card.select(index, value)
        except ValueError:
            return REFUSED
        del self.cards[identity]
        try:
            result = self.owner.client.request_sync("select_task_card", {
                "delivery_id": issued.delivery_id, "binding_version": issued.binding_version,
                "interaction_id": identity, "index": index, "input": value,
                "channel_id": endpoint, "channel_kind": kind, "control_scope_key": scope,
            })
            if result.get("ok") is True:
                return ACCEPTED
            if result.get("ok") is False:
                return REFUSED
        except Exception as exc:
            logging.getLogger(__name__).error("Manager card receipt failed (%s)", type(exc).__name__)
        return UNCERTAIN

    def take(self, background: bool | None = None) -> int | TaskEventPacket:
        if self.claim is not None:
            return FAILED
        try:
            self.reader.recv(65536)
        except BlockingIOError:
            pass
        deferred = False

        def eligible(item: dict[str, Any]) -> bool:
            nonlocal deferred
            if item.get("event_kind") != TRIAGE_PACKET:
                return _eligible(item)
            # A legacy consumer cannot receive private background observations.
            deferred = background is False
            return background is True

        try:
            rows = self.owner.drain_events_sync(limit=1, eligible=eligible)["events"]
        except Exception as exc:
            logging.getLogger(__name__).error("Manager event drain failed (%s)", type(exc).__name__)
            return RETRY
        if not rows:
            if deferred:
                return DEFERRED
            # Keep polling while interactive authority or an effect receipt
            # belongs to this attachment. Native cannot withdraw it yet.
            return RETAINED if self.cards or self.pending_ack or self.uncertain else EMPTY
        event = delivery_payload(rows[0])
        try:
            pending = self.pending_ack.get(event["delivery_id"])
            if pending is not None:
                return self._confirm(pending)
            if event["delivery_id"] in self.uncertain:
                return self._uncertain(event)
            kind = event["event_kind"]
            if kind == TRIAGE_PACKET:
                if not self.owner.current_triage_entry(event) or "observation" in self.owner.delivered_event_parts(event):
                    return ADVANCED if self.owner.settle_event(event, accepted=True) else RETRY
                route = event.get("route") or {}
                reply = ("", "", "", "")
                if (route.get("channel_kind") in {"socket", "telegram"} and route.get("endpoint_id")
                        and route.get("control_scope_key") and route.get("reply_target")):
                    reply = (route["endpoint_id"], route["channel_kind"],
                             json.dumps(route["reply_target"], ensure_ascii=False, allow_nan=False),
                             route["control_scope_key"])
                packet: TaskEventPacket = (uuid4().hex, event["delivery_id"], ("observation", triage_notice_text(event)), *reply)
                self.claim = _Delivery(event, deque([("observation", packet)]))
                return packet
            control_only = terminal_is_control_only(kind, event)
            if control_only and not terminal_has_user_actions(event):
                return ADVANCED if self.owner.settle_event(event, accepted=True) else RETRY
            completed = self.owner.delivered_event_parts(event)
            route = event["route"]
            target = json.dumps(route["reply_target"], ensure_ascii=False, allow_nan=False)
            common = event["delivery_id"], route["endpoint_id"], route["channel_kind"], target, route["control_scope_key"]
            if not all(isinstance(v, str) and v and "\0" not in v and len(v.encode()) <= 16 * 1024 * 1024 for v in common):
                raise ValueError("invalid notification fields")
            parts: deque[tuple[str, TaskEventPacket]] = deque()

            def append(key: str, content: str | TaskAttachment | TaskCardPacket | TaskProposalPacket) -> None:
                if isinstance(content, tuple) and len(content) == 2 and len(content[1].encode()) > 1024 * 1024:
                    raise ValueError("oversize task card")
                parts.append((key, (uuid4().hex, common[0], content, common[1], common[2], common[3], common[4])))

            issued = None

            def resolve(key: str, interaction: str, raw_id: str) -> None:
                if interaction not in {"bunshin_approval", "bunshin_clarification", "bunshin_architecture_review"}:
                    raise ValueError("unknown task interaction")
                identity = card_id(interaction, raw_id)
                self.cards.pop(identity, None)
                if key not in completed:
                    text = "Bunshin request closed." if control_only else str(event.get("summary") or "Bunshin request closed.")
                    projection, _ = TaskCard(identity, interaction, text, ()).project(resolved=True)
                    append(key, ("resolve", json.dumps(projection, ensure_ascii=False)))

            if kind == "workflow_terminal" or control_only:
                for index, item in enumerate(event.get("resolved_interactions") or []):
                    resolve(f"interaction:{index}", item["interaction_kind"], item["interaction_id"])
            files = [] if control_only else event.get("attachments") or []
            for index, item in enumerate(files):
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
                digest = (self.owner.verified_delivery_digest(path, review=True) if kind == "architecture_review_pending"
                          else self.owner.verified_delivery_digest(path))
                append(key, (path, name, mime, caption, digest))
            if kind in REQUESTS and "primary" not in completed:
                card = task_card(event)
                version = event["binding_version"]
                if type(version) is not int or version < 1:
                    raise ValueError("invalid task binding")
                if card.identity not in self.cards and len(self.cards) >= 64:
                    raise ValueError("too many open task cards")
                projection, tokens = card.project()
                issued = _Issued(card, tokens, common[0], version, (common[1], common[2], common[4]))
                append("primary", ("open", json.dumps(projection, ensure_ascii=False)))
            elif kind == "clarification_resolved":
                resolve("primary", "bunshin_clarification", event["clarification_id"])
            elif kind == "architecture_review_resolved":
                revision = event["architecture_revision_id"]
                if not revision:
                    raise ValueError("missing resolved revision")
                resolve("primary", "bunshin_architecture_review", f"bunshin_v2_architecture_{revision}")
            elif not control_only and "primary" not in completed:
                text = str(event.get("summary") or event.get("status") or "Bunshin workflow completed.")
                if "\0" in text or len(text.encode()) > 16 * 1024 * 1024:
                    raise ValueError("invalid task summary")
                append("primary", text)
            if event.get("memory_candidates") and "memory_proposals" not in completed:
                append("memory_proposals", _proposal(event))
            if not parts:
                return ADVANCED if self.owner.settle_event(event, accepted=True) else RETRY
            if _delivers_background_result(event) and not self.owner.begin_background_delivery(event):
                return ADVANCED
            self.claim = _Delivery(event, parts, issued)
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
            if delivery.event["event_kind"] == TRIAGE_PACKET:
                self.owner.release_event_claim(delivery.event)
                return ADVANCED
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
        if delivery.issued:
            self.cards[delivery.issued.card.identity] = delivery.issued
        return ADVANCED if self.owner.settle_event(delivery.event, accepted=True) else RETRY

    def _uncertain(self, event: dict[str, Any]) -> int:
        key = event["delivery_id"]
        self.uncertain.add(key)
        try:
            self.owner.mark_delivery_uncertain(event, background=_delivers_background_result(event))
        except Exception as exc:
            logging.getLogger(__name__).error("Manager uncertainty receipt failed (%s)", type(exc).__name__)
            return RETRY
        self.uncertain.discard(key)
        return ADVANCED
