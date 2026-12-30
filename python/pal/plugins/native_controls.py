"""Physical plugin callbacks for native human controls.

The resident resolves command and action slots separately. No channel target,
command registry or permission decision is retained by the language adapter.
"""
from __future__ import annotations

from collections.abc import Callable
from contextvars import ContextVar
from dataclasses import dataclass
import json
from typing import Any

from pal.control.contracts import (
    ControlAction, ControlCommandInvocation, ControlCommandSpec, ControlInteractionSpec, InteractionResult,
)
from pal.core.control_action_registry import ControlActionSpec
from pal.shared.isolated_text import IsolatedTextModel, TextEndpoint
from pal.plugins.native_text import TextInvocationError
from pal.plugins.native_text_mailbox import NativeTextMailbox
from pal.shared.native_text_endpoint import text_endpoint_from_capture


@dataclass(frozen=True)
class TextControlAction(ControlAction):
    """A parser requests names. Only the resident supplies endpoint observations."""
    text_endpoints: tuple[str | None, ...] = ()
    captures: tuple[TextEndpoint, ...] = ()
    text_run: bool = False
    model: IsolatedTextModel | None = None
    session: str = ""
    review_request: bool = False
    reservation: dict[str, str] | None = None
    review_profile: str | None = None
    review_failure: str | None = None


@dataclass
class _Delivery:
    action: ControlAction
    replies: list[str]
    active: bool = True
    review: dict[str, Any] | None = None
    changed: bool = False


_delivery: ContextVar[_Delivery | None] = ContextVar("pal_plugin_delivery", default=None)


async def reply(action: ControlAction, text: str) -> None:
    """Collect text for the resident's exact, still outstanding human route."""
    delivery = _delivery.get()
    if delivery is None or not delivery.active or delivery.action is not action:
        raise RuntimeError("plugin control reply outside its invocation")
    if type(text) is not str or not text or "\0" in text:
        raise ValueError("invalid plugin control reply")
    delivery.replies.append(text)


def deadline_changed(action: ControlAction) -> None:
    delivery = _delivery.get()
    if delivery is None or delivery.action is not action or not delivery.active:
        raise RuntimeError("deadline wake outside control")
    delivery.changed = True


def review_receipt(action: TextControlAction, value: dict[str, Any] | None) -> None:
    """Record a machine receipt separately from the text returned to a human."""
    delivery = _delivery.get()
    if (delivery is None or delivery.action is not action or not delivery.active or delivery.review is not None
            or not action.review_request or action.review_failure is not None or delivery.replies):
        raise RuntimeError("invalid review delivery")
    delivery.review = {"evidence" if action.reservation else "reservation": value}


@dataclass(frozen=True)
class Callbacks:
    generation: int
    commands: tuple[ControlCommandSpec, ...]
    actions: tuple[tuple[str, ControlActionSpec], ...]
    interactions: tuple[ControlInteractionSpec, ...] = ()

    review_wake: Callable[[], int | TextControlAction] | None = None

    review_tool: Callable[[dict[str, Any]], ControlAction] | None = None

    def prepare_review(self, slot: int, arguments: dict[str, Any]) -> str:
        if self.review_tool is None or not 1 <= slot <= len(self.actions) or type(arguments) is not dict:
            raise ValueError("review service unavailable")
        result = self.review_tool(arguments)
        if result.action_kind != self.actions[slot - 1][0] or result.requires_user_confirmation:
            raise ValueError("invalid review service action")
        return self._encode_action(result)

    def review_due(self, slot: int) -> str:
        if self.review_wake is None:
            raise ValueError("review wake unavailable")
        result = self.review_wake()
        if type(result) is int and 0 <= result < 2**31:
            return json.dumps({"delay": result})
        if not isinstance(result, TextControlAction) or result.action_kind != self.actions[slot - 1][0] or not result.review_request:
            raise ValueError("invalid review wake")
        return self._encode_action(result)

    def describe(self, owner: str) -> dict[str, Any]:
        commands, actions = [], []
        keys = []
        for interaction in self.interactions:
            if not isinstance(interaction, ControlInteractionSpec) or not callable(interaction.handler):
                raise ValueError("invalid interaction parser")
            keys.append(interaction.action_key)
        for spec in self.commands:
            if not isinstance(spec, ControlCommandSpec) or not callable(spec.handler):
                raise ValueError("invalid command parser")
            if spec.confirm_policy not in ("none", "confirm"):
                raise ValueError("unsupported plugin confirmation")
            key = spec.interaction_action_key.strip()
            commands.append({
                "confirm": spec.confirm_policy == "confirm",
                "name": spec.name, "aliases": spec.aliases, "usage": spec.usage,
                "description": spec.description, "public": spec.show_in_panel,
                "interaction": "" if key == "control.command.run" else key,
                "label": (spec.panel_label or spec.name) if spec.show_in_panel and spec.panel_button else "",
            })
        for kind, action in self.actions:
            if not isinstance(action, ControlActionSpec) or not callable(action.handler) or kind.strip() != kind:
                raise ValueError("invalid action handler")
            actions.append({"kind": kind, "access": action.lifecycle_access.value,
                            "maintenance": action.allow_during_maintenance})
        return {"owner": owner, "binding": self.generation, "commands": commands, "actions": actions, "interactions": keys}

    def parse(self, slot: int, request: dict[str, Any]) -> str:
        spec = self.commands[slot - 1]
        invocation = ControlCommandInvocation(request["name"], tuple(request["argv"]), request["text"], source_kind=request["source"],
                                              control_scope=tuple(request.get("control_scope", ())))
        return self._encode_action(spec.handler(invocation))

    def interact(self, slot: int, request: dict[str, Any]) -> str:
        spec = self.interactions[slot - 1]
        if spec.action_key != request["key"] or not request["identity"]:
            raise ValueError("interaction binding mismatch")
        result = InteractionResult(request["identity"], "control_panel", spec.action_key)
        return self._encode_action(spec.handler(result))

    @staticmethod
    def _encode_action(action: ControlAction | None) -> str:
        if not isinstance(action, ControlAction) or action.route is not None or action.delivery is not None or (
            action.native_action_binding is not None or action.trusted_actor or type(action.requires_user_confirmation) is not bool
        ):
            raise ValueError("unsupported plugin action")
        wire: dict[str, Any] = {"kind": action.action_kind, "scope": action.target_scope, "args": action.args,
                                "target": action.target_id, "notes": action.notes, "confirm": action.requires_user_confirmation}
        if isinstance(action, TextControlAction):
            if action.model is not None or action.session or action.captures or not 1 <= len(action.text_endpoints) <= 2 or any(
                name is not None and (type(name) is not str or not name or "\x00" in name) for name in action.text_endpoints
            ):
                raise ValueError("invalid endpoint observation request")
            wire["text_endpoints"] = action.text_endpoints
            if action.review_request:
                if action.text_run or action.reservation or action.review_profile or action.review_failure:
                    raise ValueError("invalid review parser request")
                wire["review_request"] = True
            if action.text_run:
                wire["text_run"] = True
        return json.dumps(wire, allow_nan=False)

    async def execute(self, slot: int, payload: dict[str, Any], captures: list[list[str]] | None = None,
                      text_loan: list[Any] | None = None, *, reservation: dict[str, str] | None = None,
                      review_profile: str | None = None, review_failure: str | None = None) -> str:
        kind, spec = self.actions[slot - 1]
        if kind != payload["kind"]:
            raise ValueError("action binding mismatch")
        action = ControlAction(kind, payload["scope"], target_id=payload["target"],
                               args=payload["args"], notes=payload["notes"], requires_user_confirmation=payload["confirm"])
        if reservation is not None and (payload.get("review_request") is not True or not captures
                                        or (review_profile is None) == (review_failure is None)
                                        or (review_profile is None) != (text_loan is None)):
            raise ValueError("invalid review continuation")
        mailbox = None
        if text_loan is not None and (not captures or type(text_loan) is not list or len(text_loan) != 3 or payload.get("text_run") is not True):
            raise ValueError("invalid text loan")
        if captures is not None:
            if type(captures) is not list or len(captures) > 2 or any(
                type(row) is not list or len(row) != 2 or any(type(item) is not str or not item for item in row) for row in captures
            ):
                raise ValueError("invalid endpoint observation")
            if text_loan is not None:
                endpoints = dict(captures)
                if any(endpoints[row[0]] != row[1] for row in captures):
                    raise ValueError("inconsistent endpoint capture")
                mailbox = NativeTextMailbox(captures[0][0], tuple(endpoints.items()), loan=(text_loan[0], text_loan[1], text_loan[2]))
                facts = tuple(mailbox.model.capture(key) for key in endpoints)
            else:
                facts = tuple(text_endpoint_from_capture(row[0], row[1]) for row in captures)
            action = TextControlAction(kind, payload["scope"], target_id=payload["target"], args=payload["args"],
                                       notes=payload["notes"], requires_user_confirmation=payload["confirm"], captures=facts,
                                       text_run=mailbox is not None, model=mailbox.model if mailbox else None,
                                       session=mailbox.token if mailbox else "", review_request=payload.get("review_request") is True,
                                       reservation=reservation, review_profile=review_profile, review_failure=review_failure)
        delivery = _Delivery(action, [])
        token = _delivery.set(delivery)
        try:
            if await spec.handler(action) is not None:
                raise ValueError("unexpected plugin action result")
            if delivery.review is not None:
                if delivery.replies:
                    raise RuntimeError("mixed review and human delivery")
                return json.dumps(delivery.review, allow_nan=False)
            if delivery.changed and self.review_wake is not None:
                return json.dumps({"replies": delivery.replies, "deadline_changed": True})
            return json.dumps({"replies": delivery.replies})
        except TextInvocationError as error:
            if mailbox is None:
                raise
            return json.dumps({"text_failure": {"submission": error.submission, "kind": error.kind, "diagnostic": error.diagnostic}})
        finally:
            delivery.active = False
            _delivery.reset(token)
            if mailbox is not None:
                mailbox.close()
