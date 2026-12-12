"""Physical plugin callbacks for native human controls.

The resident resolves command and action slots separately. No channel target,
command registry or permission decision is retained by the language adapter.
"""
from __future__ import annotations

from contextvars import ContextVar
from dataclasses import dataclass
import json
from typing import Any

from pal.control.contracts import ControlAction, ControlCommandInvocation, ControlCommandSpec
from pal.core.control_action_registry import ControlActionSpec


@dataclass
class _Delivery:
    action: ControlAction
    replies: list[str]
    active: bool = True


_delivery: ContextVar[_Delivery | None] = ContextVar("pal_plugin_delivery", default=None)


async def reply(action: ControlAction, text: str) -> None:
    """Collect text for the resident's exact, still outstanding human route."""
    delivery = _delivery.get()
    if delivery is None or not delivery.active or delivery.action is not action:
        raise RuntimeError("plugin control reply outside its invocation")
    if type(text) is not str or not text or "\0" in text:
        raise ValueError("invalid plugin control reply")
    delivery.replies.append(text)


@dataclass(frozen=True)
class Callbacks:
    generation: int
    commands: tuple[ControlCommandSpec, ...]
    actions: tuple[tuple[str, ControlActionSpec], ...]

    def describe(self, owner: str) -> dict[str, Any]:
        commands, actions = [], []
        for spec in self.commands:
            if not isinstance(spec, ControlCommandSpec) or not callable(spec.handler):
                raise ValueError("invalid command parser")
            if spec.confirm_policy != "none" or spec.interaction_action_key.strip() not in ("", "control.command.run"):
                raise ValueError("unsupported plugin confirmation or interaction")
            commands.append({
                "name": spec.name, "aliases": spec.aliases, "usage": spec.usage,
                "description": spec.description, "public": spec.show_in_panel,
                "label": (spec.panel_label or spec.name) if spec.show_in_panel and spec.panel_button else "",
            })
        for kind, action in self.actions:
            if not isinstance(action, ControlActionSpec) or not callable(action.handler) or kind.strip() != kind:
                raise ValueError("invalid action handler")
            actions.append({"kind": kind, "access": action.lifecycle_access.value,
                            "maintenance": action.allow_during_maintenance})
        return {"owner": owner, "binding": self.generation, "commands": commands, "actions": actions}

    def parse(self, slot: int, request: dict[str, Any]) -> str:
        spec = self.commands[slot - 1]
        invocation = ControlCommandInvocation(request["name"], tuple(request["argv"]), request["text"], source_kind=request["source"])
        action = spec.handler(invocation)
        if not isinstance(action, ControlAction) or action.route is not None or action.delivery is not None or (
            action.native_action_binding is not None or action.trusted_actor or action.requires_user_confirmation
        ):
            raise ValueError("unsupported plugin action")
        return json.dumps({"kind": action.action_kind, "scope": action.target_scope, "args": action.args,
                           "target": action.target_id, "notes": action.notes}, allow_nan=False)

    async def execute(self, slot: int, payload: dict[str, Any]) -> str:
        kind, spec = self.actions[slot - 1]
        if kind != payload["kind"]:
            raise ValueError("action binding mismatch")
        action = ControlAction(kind, payload["scope"], target_id=payload["target"],
                               args=payload["args"], notes=payload["notes"])
        delivery = _Delivery(action, [])
        token = _delivery.set(delivery)
        try:
            if await spec.handler(action) is not None:
                raise ValueError("unexpected plugin action result")
            return json.dumps({"replies": delivery.replies})
        finally:
            delivery.active = False
            _delivery.reset(token)
