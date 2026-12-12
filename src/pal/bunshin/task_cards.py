"""Project a Manager request and reconstruct choices from the durable request only."""
from __future__ import annotations

from dataclasses import dataclass
from hashlib import sha256
from typing import Any
from uuid import uuid4

from pal.bunshin.interactions import (
    bunshin_approval_delivery, bunshin_architecture_review_delivery,
)
from pal.control.contracts import ControlRoute

REQUESTS = frozenset({"approval_requested", "clarification_requested", "architecture_review_pending"})


def card_id(kind: str, identity: str) -> str:
    if not isinstance(identity, str) or not identity.strip():
        raise ValueError("missing interaction identity")
    return "task_card_" + sha256(f"{kind}\0{identity}".encode()).hexdigest()


@dataclass(frozen=True)
class TaskCard:
    identity: str
    kind: str
    text: str
    choices: tuple[tuple[str, dict[str, Any]], ...]
    question_ids: tuple[str, ...] = ()

    def project(self, *, resolved: bool = False) -> tuple[dict[str, Any], dict[str, int]]:
        tokens: dict[str, int] = {}

        def action(index: int, label: str) -> dict[str, str]:
            token = "task_action_" + uuid4().hex
            tokens[token] = index
            return {"label": label, "token": token}

        buttons = [action(index, label) for index, (label, _) in enumerate(self.choices)]
        inputs = []
        if not resolved and (self.question_ids or self.kind == "bunshin_architecture_review"):
            label = "Answer" if self.question_ids else "Edit"
            inputs.append({"input_id": "value", "label": label, "value": "", "multiline": True,
                           "submit": action(-1, label)})
        return {
            "interaction_id": self.identity, "interaction_kind": self.kind,
            "revision": uuid4().hex, "text": self.text, "expires_at": None,
            "buttons": [buttons] if buttons else [], "inputs": inputs, "items": [],
        }, tokens

    def select(self, index: int, value: str | None) -> dict[str, Any]:
        if type(index) is not int:
            raise ValueError("invalid selection")
        if 0 <= index < len(self.choices) and value is None:
            return dict(self.choices[index][1])
        if (index != -1 or not isinstance(value, str) or not value.strip()
                or "\0" in value or len(value.encode()) > 65536):
            raise ValueError("invalid card input")
        if self.kind == "bunshin_architecture_review":
            return {"decision": "edit", "edit_instruction": value}
        lines = [value] if len(self.question_ids) == 1 else value.splitlines()
        if not self.question_ids or len(lines) != len(self.question_ids) or any(not line.strip() for line in lines):
            raise ValueError("expected one answer per question")
        return {"answers": [{"question_id": key, "answer": line}
                            for key, line in zip(self.question_ids, lines, strict=True)]}


def task_card(event: dict[str, Any]) -> TaskCard:
    kind = event["event_kind"]
    if kind == "clarification_requested":
        identity = card_id("bunshin_clarification", event["clarification_id"])
        questions = event["questions"]
        ids = tuple(q.get("id") or q.get("question_id") for q in questions)
        if not ids or not all(isinstance(key, str) and key.strip() for key in ids) or len(set(ids)) != len(ids):
            raise ValueError("invalid question identities")
        texts = []
        options = []
        for i, question in enumerate(questions, 1):
            prompt = str(question.get("question") or "").strip()
            if not prompt:
                raise ValueError("empty question")
            texts.append(f"{i}. {prompt}")
            for option in question.get("options") or []:
                answer = str(option.get("label") or option.get("answer") or "").strip()
                if not answer:
                    raise ValueError("empty option")
                texts.append(f"- {answer}: {option.get('description') or answer}")
                if len(ids) == 1 and len(options) < 3:
                    options.append((answer, {"answers": [{"question_id": ids[0], "answer": answer}]}))
        if len(ids) > 1:
            texts.append("Reply with one answer per line, in order.")
        else:
            texts.append("Reply with a custom answer.")
        return TaskCard(identity, "bunshin_clarification", "\n".join(texts), tuple(options), ids)
    route = ControlRoute(endpoint_id="", channel_kind="")
    if kind == "approval_requested":
        if not isinstance(event.get("approval_id"), str) or not event["approval_id"].strip():
            raise ValueError("missing approval identity")
        delivery = bunshin_approval_delivery(event, route)
    elif kind == "architecture_review_pending":
        delivery = bunshin_architecture_review_delivery(event, route)
    else:
        raise ValueError("unknown task request")
    if delivery is None or delivery.interaction is None:
        raise ValueError("incomplete task request")
    spec = delivery.interaction
    choices = []
    for row in spec.buttons:
        for button in row:
            decision = button.action_args["args"]["decision"]
            if decision != "edit":
                choices.append((button.label, {"decision": decision}))
    return TaskCard(card_id(spec.interaction_kind, spec.interaction_id), spec.interaction_kind, spec.text, tuple(choices))
