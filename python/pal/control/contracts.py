from __future__ import annotations

from collections.abc import Callable
from dataclasses import dataclass, field
from typing import Any, Literal, Protocol
from uuid import uuid4

from pal.foundation.persistence import utc_now


@dataclass(frozen=True)
class ControlRoute:
    endpoint_id: str
    channel_kind: str
    reply_target: dict[str, Any] = field(default_factory=dict)
    control_scope_key: str = ""
    correlation_id: str | None = None


@dataclass(frozen=True, slots=True)
class CommandRegistryStatus:
    commands: tuple[str, ...]
    alias_count: int

    def as_configuration(self) -> dict[str, Any]:
        return {"command_count": len(self.commands), "alias_count": self.alias_count,
                "commands": list(self.commands), "source": "resident_control_registry"}


@dataclass(frozen=True)
class ControlCommandInvocation:
    command_name: str
    argv: tuple[str, ...] = ()
    raw_text: str = ""
    route: ControlRoute | None = None
    source_kind: str = ""
    origin_event_id: str = ""
    control_scope: tuple[str, ...] = ()


ControlDeliveryKind = Literal[
    "reply",
    "interactive_open",
    "interactive_update",
    "interactive_resolve",
    "interactive_expire",
    "endpoint_status",
    "attachment",
]


@dataclass(frozen=True)
class ControlDelivery:
    delivery_kind: ControlDeliveryKind
    route: ControlRoute | None = None
    text: str = ""
    interaction: InteractionMessageSpec | None = None
    payload: dict[str, Any] = field(default_factory=dict)
    endpoint_id: str | None = None


@dataclass(frozen=True)
class ControlAction:
    action_kind: str
    target_scope: str
    target_id: str | None = None
    requires_user_confirmation: bool = False
    args: dict[str, Any] = field(default_factory=dict)
    route: ControlRoute | None = None
    delivery: ControlDelivery | None = None
    notes: str = ""
    trusted_actor: str = ""
    # Owner-issued mount/slot. Never decoded from a channel action payload.
    native_action_binding: tuple[int, int] | None = field(default=None, repr=False)


@dataclass(frozen=True)
class InteractionButtonSpec:
    label: str
    action_key: str
    action_args: dict[str, Any] = field(default_factory=dict)


@dataclass(frozen=True)
class InteractionInputSpec:
    input_id: str
    label: str
    value: str
    submit: InteractionButtonSpec
    multiline: bool = True


@dataclass(frozen=True)
class InteractionItemSpec:
    item_id: str
    title: str
    text: str
    state: str = ""
    buttons: tuple[tuple[InteractionButtonSpec, ...], ...] = ()


@dataclass(frozen=True)
class InteractionMessageSpec:
    """Channel-neutral Markdown body and plain-text button labels."""

    interaction_id: str
    interaction_kind: str
    route: ControlRoute | None = None
    text: str = ""
    buttons: tuple[tuple[InteractionButtonSpec, ...], ...] = ()
    expires_at: str | None = None
    revision: str = ""
    items: tuple[InteractionItemSpec, ...] = ()
    inputs: tuple[InteractionInputSpec, ...] = ()


@dataclass(frozen=True)
class InteractionResult:
    interaction_id: str
    interaction_kind: str
    action_key: str
    action_args: dict[str, Any] = field(default_factory=dict)
    route: ControlRoute | None = None

    trusted_actor: str = ""


ControlCommandHandler = Callable[[ControlCommandInvocation], ControlAction | None]
ControlInteractionHandler = Callable[[InteractionResult], ControlAction | None]


@dataclass(frozen=True)
class ControlInteractionSpec:
    action_key: str
    handler: ControlInteractionHandler


@dataclass(frozen=True)
class ControlCommandSpec:
    name: str
    handler: ControlCommandHandler
    aliases: tuple[str, ...] = ()
    description: str = ""
    usage: str = ""
    show_in_panel: bool = False
    panel_group: str = "builtin"
    panel_button: bool = False
    panel_label: str = ""
    interaction_action_key: str = ""
    confirm_policy: str = "none"


@dataclass(frozen=True)
class ControlEvent:
    event_kind: str
    source_kind: str
    payload: dict[str, Any]
    route: ControlRoute | None = None
    response_handle: dict[str, Any] | None = None
    correlation_id: str | None = None
    created_at: str = field(default_factory=utc_now)
    event_id: str = field(default_factory=lambda: str(uuid4()))


class ControlCommandLease(Protocol):
    def close(self) -> None:
        ...


class ControlPlanePort(Protocol):
    def parse_event(self, event: ControlEvent) -> ControlAction | None:
        ...

    def handle_interaction(self, result: InteractionResult) -> ControlAction | None:
        ...

    def install_commands(self, owner: str, specs: tuple[ControlCommandSpec, ...], *,
                         interactions: tuple[ControlInteractionSpec, ...] = ()) -> ControlCommandLease:
        ...

    def list_panel_commands(self) -> list[ControlCommandSpec]:
        ...

    def render_panel_text(self) -> str:
        ...

    def catalog_payload(self) -> dict[str, list[dict[str, str]]]:
        ...
