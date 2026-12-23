from __future__ import annotations

from dataclasses import dataclass, field
from typing import Any, Callable, Protocol

from pydantic import BaseModel

from pal.execution.contracts import CapabilityCall, CapabilityDescriptor, CapabilityResult
from pal.execution.tool_facade import (
    EmptyToolInput,
    StructuredToolOutput,
    ToolExecutionSemantics,
    ToolGuidance,
)


INTROSPECTION_NAMESPACE = "introspection"
OPERATION_NAMESPACE = "operation"
# Module-level actions are routed through the exact same O(1) dispatch table as
# instance-level actions. Using a hard sentinel keeps the key shape uniform.
SINGLETON_TARGET = "__singleton__"


@dataclass(frozen=True)
class CapabilityNodeBlueprint:
    # A blueprint is import-time metadata only. It is not yet a runtime node.
    namespace: str
    scope: str
    kind: str
    source: str
    target_kind: str
    path_module_id: str | None = None
    iterable_resolver: str | None = None
    target_id_resolver: str | None = None
    target_label_resolver: str | None = None
    metadata: dict[str, Any] = field(default_factory=dict)


@dataclass(frozen=True)
class CapabilityActionBlueprint:
    namespace: str
    scope: str
    action_name: str
    handler_name: str
    guidance: ToolGuidance
    async_handler_name: str | None = None
    family: str = ""
    aliases: tuple[str, ...] = ()
    InputModel: type[BaseModel] = EmptyToolInput
    OutputModel: type[BaseModel] = StructuredToolOutput
    execution: ToolExecutionSemantics = field(kw_only=True)
    examples: tuple[dict[str, Any], ...] = ()
    metadata: dict[str, Any] = field(default_factory=dict)


@dataclass
class HydratedCapabilityNode:
    # Hydrated nodes are the runtime truth. They also record exactly which
    # dispatch/search entries were registered so subtree teardown can delete
    # them precisely instead of scanning whole tables.
    node_id: str
    namespace: str
    scope: str
    kind: str
    module_id: str
    source: str
    target_kind: str
    target_id: str
    target_label: str
    metadata: dict[str, Any] = field(default_factory=dict)
    children: list[str] = field(default_factory=list)
    bound_action_keys: list[tuple[str, str]] = field(default_factory=list)
    search_record_ids: list[str] = field(default_factory=list)


class BindingAdmissionPort(Protocol):
    @property
    def live(self) -> bool: ...
    @live.setter
    def live(self, value: bool) -> None: ...


@dataclass
class BindingAdmission:
    """Live mount authority shared by immutable registry snapshots."""

    live: bool = True


@dataclass(frozen=True)
class BoundCapabilityAction:
    canonical_path: str
    target_id: str
    descriptor: CapabilityDescriptor
    callable: Callable[[CapabilityCall], CapabilityResult]
    async_callable: Callable[[CapabilityCall], Any] | None = None
    admission: BindingAdmissionPort = field(default_factory=BindingAdmission, compare=False, repr=False)


@dataclass
class MountedSubtreeHandle:
    # A mounted subtree handle is the teardown contract for one hydration
    # result. PalCore keeps governance, but teardown is driven by these exact
    # recorded keys/ids.
    module_id: str
    nodes: list[HydratedCapabilityNode] = field(default_factory=list)
    descriptors: list[CapabilityDescriptor] = field(default_factory=list)
    bound_actions: list[BoundCapabilityAction] = field(default_factory=list)
    node_ids: list[str] = field(default_factory=list)
    bound_action_keys: list[tuple[str, str]] = field(default_factory=list)
    search_record_ids: list[str] = field(default_factory=list)
    mounted: bool = False
    admission: BindingAdmissionPort = field(default_factory=BindingAdmission, compare=False, repr=False)


def capability_node(
    *,
    namespace: str,
    scope: str,
    kind: str,
    source: str,
    target_kind: str,
    path_module_id: str | None = None,
    iterable_resolver: str | None = None,
    target_id_resolver: str | None = None,
    target_label_resolver: str | None = None,
    metadata: dict[str, Any] | None = None,
):
    def decorator(cls):
        existing = list(getattr(cls, "__capability_node_blueprints__", ()))
        existing.append(
            CapabilityNodeBlueprint(
                namespace=namespace,
                scope=scope,
                kind=kind,
                source=source,
                target_kind=target_kind,
                path_module_id=path_module_id,
                iterable_resolver=iterable_resolver,
                target_id_resolver=target_id_resolver,
                target_label_resolver=target_label_resolver,
                metadata=dict(metadata or {}),
            )
        )
        cls.__capability_node_blueprints__ = existing
        return cls

    return decorator


def capability_action(
    *,
    namespace: str,
    scope: str,
    action_name: str,
    family: str = "",
    aliases: tuple[str, ...] = (),
    InputModel: type[BaseModel] = EmptyToolInput,
    OutputModel: type[BaseModel] = StructuredToolOutput,
    guidance: ToolGuidance,
    execution: ToolExecutionSemantics,
    examples: tuple[dict[str, Any], ...] = (),
    async_handler_name: str | None = None,
    metadata: dict[str, Any] | None = None,
):
    if not isinstance(execution, ToolExecutionSemantics):
        raise TypeError("explicit tool execution semantics required")
    if not isinstance(guidance, ToolGuidance):
        raise TypeError("capability_action requires a ToolGuidance instance")

    def decorator(fn):
        existing = list(getattr(fn, "__capability_action_blueprints__", ()))
        existing.append(
            CapabilityActionBlueprint(
                namespace=namespace,
                scope=scope,
                action_name=action_name,
                handler_name=fn.__name__,
                async_handler_name=str(async_handler_name or "").strip() or None,
                family=family,
                aliases=tuple(aliases),
                InputModel=InputModel,
                OutputModel=OutputModel,
                guidance=guidance,
                execution=execution,
                examples=tuple(dict(item) for item in examples),
                metadata=dict(metadata or {}),
            )
        )
        fn.__capability_action_blueprints__ = existing
        return fn

    return decorator
