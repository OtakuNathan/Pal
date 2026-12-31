"""Scoped Python language adapter for the native Active Tool execution host.

NativeToolExecutionHost owns the frozen tool surface, dispatch index,
discovery catalog, stagnation guard, and Resident turn loop in C++.
This module only hosts optional Python plugin tool handlers, approval
boundary checks, and delivery settlement tokens per opened runtime root.
"""
from __future__ import annotations

from collections import deque
from contextlib import AbstractContextManager
from collections.abc import Awaitable, Callable, Coroutine, Mapping
from dataclasses import dataclass, field, replace
from copy import deepcopy
from functools import partial
from graphlib import TopologicalSorter
import asyncio
import importlib
from importlib.resources import files
import inspect
import json
import logging
from pathlib import Path
import stat
import sys
import threading
import tomllib
import uuid
from typing import TYPE_CHECKING, Any, Literal, cast

from pal.execution import native_approval
from pal.execution.tool_observations import ToolObservations
from pal.execution.discovery_terms import DOMAIN_ALIASES, search_domain_catalog
from pal.execution.native_search_rank import build_rank_manifest
from pal.plugins.native_imports import registration_imports
from pal.shared.facet_publication import FacetPublication as FacetPublication
from pal.shared.ports import PortKey
from pal.shared.tool_outcomes import EffectOutcome, RetryDirective

if TYPE_CHECKING:
    from pal.control.contracts import ControlAction, ControlCommandSpec, ControlInteractionSpec
    from pal.core.control_action_registry import ControlActionSpec
    from pal.plugins.native_controls import Callbacks, TextControlAction
    from pal.execution.contracts import CapabilityResult
    from pal.foundation.artifact import StoredArtifact
    from pal.shared.result_snapshot import ResultSnapshotRef
    from pal.shared.tool_protocol import ToolAffordance

# Reply tuple matching portal::py_backend::converter<ToolFacetInvokeReply>:
# (transport_ok, ok, status, content, structured_json, provider_id, diagnostic,
#  stop_after_batch, finalization_required, stagnation_structured_json,
#  stagnation_text, delivery_token, contexts, receipt[, captures])
# On a transport success, diagnostic may instead be a one-element tuple
# carrying independently budgeted model-result metadata JSON.
# Each context is (content, semantic_kind, metadata_json, artifact_ids): what
# the tool declared for the user's side of the conversation, in the order it
# declared it.
FacetToolContextTuple = tuple[str, str, str, tuple[str, ...]]
# Only a resident-owned result reader may supply a checkpoint acknowledgement.
FacetContextWire = FacetToolContextTuple | tuple[str, str, str, tuple[str, ...], str]
FacetReceiptTuple = tuple[str, str, str | None]
FacetCaptureWire = tuple[str, str, int, str]
_BaseReply = tuple[
    bool, bool, str, str, str, str, str | tuple[str], bool, bool, str | None, str | None, str | None, tuple[FacetContextWire, ...],
    FacetReceiptTuple | None,
]

# Failure facts carry only the failed step, provider and associated detail.
# Execution owns outcome, effect, retry and model-visible serialization.
_FailureFact = tuple[str, str, str]
ToolFacetReply = _FailureFact | _BaseReply | tuple[*_BaseReply, str] | tuple[*_BaseReply, tuple[FacetCaptureWire, ...]] | tuple[str, str]

_Call = tuple[str, str, str, str, str, str, int, int, int]
ToolFacetRequest = _Call | tuple[*_Call, tuple[bool, str]] | tuple[*_Call, str]


@dataclass(frozen=True)
class FacetToolDescriptor:
    is_parallel_safe: bool = field(kw_only=True)
    lifecycle_access: str = field(default="shared", kw_only=True)

    def __post_init__(self):
        if type(self.is_parallel_safe) is not bool or self.lifecycle_access not in ("shared", "exclusive", "owner_managed") or (self.is_parallel_safe and self.lifecycle_access != "shared"):
            raise ValueError(f"{self.alias}: invalid scheduling contract")

    alias: str
    canonical: str
    description: str
    input_schema: dict[str, Any]
    mode: str = "direct"  # "direct" | "indirect"
    domain: str = ""
    summary: str = ""
    tags: tuple[str, ...] = ()
    provider_id: str = "python.plugin"
    requires_approval: bool = False
    # Explicit human consent is additive to the existing policy callback.
    consent: Literal["none", "required", "on_request"] = field(default="none", kw_only=True)
    namespace: str = ""
    family: str = ""
    module_id: str = "python"
    inspect_registry: bool = False
    resident_recall: bool = False
    resident_mutation: bool = False
    resident_management: bool = False
    # Compiled model presentation only. Keep the full schema for validation
    # and contract inspection, even when local references are expanded.
    provider_schema: dict[str, Any] | None = field(default=None, kw_only=True)
    # Only man_tool exposes this. Never append it to the model tool surface.
    output_schema: dict[str, Any] | None = field(default=None, kw_only=True)
    # Target alias and condition only. The captured generation supplies the signature.
    next_tool_hints: tuple[tuple[str, str], ...] = field(default=(), kw_only=True)
    # Explicitly opt in to a public result subtree. Never part of the model schema.
    echo_tag: str = field(default="", kw_only=True)
    # Applies only to attached contexts, never to the receipt or async observations.
    context_purpose: Literal["tool_output", "prompt_context"] = field(default="tool_output", kw_only=True)


@dataclass
class FacetDeliveryHandle:
    commit: Callable[[], bool | Awaitable[bool]] | None = None
    abort: Callable[[], None | Awaitable[None]] | None = None
    acknowledge: Callable[[], None | Awaitable[None]] | None = None


@dataclass(frozen=True)
class FacetToolContext:
    """User-authority context a tool declares beside its result.

    As `ToolContextMessageIR` in the legacy runtime: reference material for the
    user's side of the conversation, never promoted to developer or system
    authority. The kernel publishes it once the batch's results are complete.
    """

    content: str
    semantic_kind: str
    metadata: Mapping[str, Any] = field(default_factory=dict)
    artifact_ids: tuple[str, ...] = ()

    def __post_init__(self) -> None:
        if not str(self.content or "").strip():
            raise ValueError("tool context content must be non-empty")
        if not str(self.semantic_kind or "").strip():
            raise ValueError("tool context semantic_kind must be non-empty")

    def as_tuple(self) -> FacetToolContextTuple:
        return (self.content, self.semantic_kind, json.dumps(dict(self.metadata), ensure_ascii=False, sort_keys=True, allow_nan=False), tuple(self.artifact_ids))


@dataclass(frozen=True)
class FacetReceipt:
    kind: Literal["complete", "failed", "rejected"]
    effect: EffectOutcome
    retry: RetryDirective | None = None

    def as_tuple(self, ok: bool) -> FacetReceiptTuple:
        if type(self.kind) is not str or self.kind not in {"complete", "failed", "rejected"}:
            raise ValueError("invalid invocation kind")
        if type(ok) is not bool or ok != (self.kind == "complete") or type(self.effect) is not EffectOutcome:
            raise ValueError("inconsistent invocation result")
        if self.kind == "rejected" and self.effect is not EffectOutcome.NOT_STARTED:
            raise ValueError("a rejected invocation cannot have started")
        if (ok and self.retry is not None) or (not ok and type(self.retry) is not RetryDirective):
            raise ValueError("invalid retry directive")
        return self.kind, self.effect.value, self.retry.value if self.retry is not None else None


@dataclass
class FacetToolOutcome:
    ok: bool
    content: str
    structured: dict[str, Any] | None = None
    status: str = ""
    provider_id: str = ""
    stop_after_batch: bool = False
    finalization_required: bool = False
    stagnation_structured_json: str | None = None
    stagnation_text: str | None = None
    delivery: FacetDeliveryHandle | None = None
    contexts: tuple[FacetToolContext, ...] = ()
    receipt: FacetReceipt | None = None
    captures: tuple[ResultSnapshotRef, ...] = ()
    transform: tuple[str, str] | None = None
    refresh_projection: bool = False
    meta: str = field(default="", kw_only=True)
    session_output_chars: int | None = field(default=None, kw_only=True)
    # On failure provide a usable action or model_metadata["recovery"].
    # Neither changes the business output schema or the operation receipt.
    affordances: tuple[ToolAffordance, ...] = field(default=(), kw_only=True)
    model_metadata: dict[str, Any] = field(default_factory=dict, kw_only=True)


FacetCloser = Callable[[], None | Awaitable[None]]
FacetToolHandler = Callable[[dict[str, Any], dict[str, Any]], FacetToolOutcome | Awaitable[FacetToolOutcome]]
FacetApprovalPolicy = Callable[[FacetToolDescriptor, dict[str, Any], dict[str, Any]], bool]


@dataclass(frozen=True)
class _TransformBinding:
    alias: str
    canonical: str
    output_tokens: int
    temperature: float


_ARTIFACT_PROVIDER = "pal.plugins_builtin.artifact.native_tools"


@dataclass(frozen=True)
class _ArtifactConsumer:
    unbound: FacetToolHandler
    bind: Callable[[FacetArtifactPort, FacetToolDescriptor], FacetToolHandler]


@dataclass(frozen=True)
class _RegisteredTool:
    descriptor: FacetToolDescriptor
    handler: FacetToolHandler
    approval_policy: FacetApprovalPolicy | None = None
    background_reader: bool = False
    publishes_captures: bool = False
    transform: _TransformBinding | None = None
    artifact_consumer: _ArtifactConsumer | None = None
    turn_destinations: bool = False
    observations: bool = False


TaskAttachment = tuple[str, str, str, str, str]  # path, filename, MIME, caption, content SHA-256
TaskCardPacket = tuple[str, str]  # open/resolve projection JSON or private observation text
TaskProposalPacket = tuple[Literal["memory_proposal"], str, str, str]  # stable batch, candidate JSON, source JSON
TaskSelection = tuple[str, str, str | None, str, str, str]
TaskEventPacket = tuple[str, str, str | TaskAttachment | TaskCardPacket | TaskProposalPacket, str, str, str, str]


@dataclass(frozen=True)
class FacetTaskEvents:
    descriptor: int
    take: Callable[[], int | TaskEventPacket]
    settle: Callable[[str, int], int | TaskEventPacket]
    select: Callable[[TaskSelection], int] | None = None
    poll: Callable[[bool], int | TaskEventPacket] | None = None
    # Stable part, public card summary, pre-existing durable result (if any).
    receipt: Callable[[], tuple[str, str, str]] | None = None


@dataclass(frozen=True)
class IncomingArtifact:
    artifact_id: str
    file_name: str
    size_bytes: int
    abort: Callable[[], bool]


@dataclass(frozen=True)
class FacetArtifactPort:
    import_stored: Callable[[StoredArtifact, str, str], Awaitable[CapabilityResult]]
    custody: Callable[[CapabilityResult], FacetDeliveryHandle | None]
    info_for_turn: Callable[[str, str], dict[str, Any]]
    receive: Callable[[str, str, str, str, bytes], IncomingArtifact] | None = None


@dataclass(frozen=True)
class FacetProjection:
    """A service can replace these handlers without replacing its owner."""
    aliases: frozenset[str]
    refresh: Callable[[Callable[[FacetToolDescriptor, FacetToolHandler], None]], FacetToolSession]


FacetCallScope = Callable[[], AbstractContextManager[None]]


@dataclass(frozen=True)
class FacetObserver:
    topic: str
    bind: Callable[[Mapping[str, FacetPublication]], FacetCallScope]


FacetDestinations = tuple[tuple[str, str, str, str], ...]


@dataclass(frozen=True)
class FacetDeadline:
    """Optional one-shot service work, enabled only with its generation's port."""
    requires: PortKey[object]
    invoke: Callable[[Any, FacetDestinations], Awaitable[int]]
    scope: FacetCallScope
    writes: frozenset[str] = frozenset()


@dataclass(frozen=True)
class FacetDeveloperGuide:
    section: str
    title: str
    text: str
    priority: int


@dataclass(frozen=True)
class FacetToolSession:
    """Optional provider return value: teardown plus compiled discovery facts.

    A provider may keep returning a plain close callable. ``search_records``
    are the legacy search records of the tools it registered, published so
    the resident can rank them with the same facts the legacy runtime uses.
    """

    close: FacetCloser | None = None
    search_records: Mapping[str, Mapping[str, Any]] = field(default_factory=dict)
    probe_idle: Callable[[], bool] | None = field(default=None, kw_only=True)
    manager_pid: int | None = field(default=None, kw_only=True)
    manager_exit: Callable[[], Awaitable[int]] | None = field(default=None, kw_only=True)
    observations: bool = field(default=False, kw_only=True)
    events: FacetTaskEvents | None = None
    artifacts: FacetArtifactPort | None = None
    artifact_consumer: tuple[str, Callable[[FacetArtifactPort, FacetToolDescriptor], FacetToolHandler]] | None = None
    control_commands: tuple[ControlCommandSpec, ...] = ()
    control_action_handlers: Mapping[str, ControlActionSpec] = field(default_factory=dict)
    control_interactions: tuple[ControlInteractionSpec, ...] = ()
    projection: FacetProjection | None = None
    publication: FacetPublication | None = None
    observer: FacetObserver | None = None
    artifact_consumers: Mapping[str, Callable[[FacetArtifactPort, FacetToolDescriptor], FacetToolHandler]] = field(default_factory=dict)
    developer_guides: tuple[FacetDeveloperGuide, ...] = field(default=(), kw_only=True)
    review_tool: Callable[[dict[str, Any]], ControlAction] | None = field(default=None, kw_only=True)
    review_wake: Callable[[], int | TextControlAction] | None = field(default=None, kw_only=True)
    deadline: FacetDeadline | None = None
    deadline_port: tuple[PortKey[object], object] | None = None

@dataclass(frozen=True)
class _InstalledService:
    turn_destinations: frozenset[str] = frozenset()
    publish_captures: bool = False
    transform: _TransformBinding | None = None


@dataclass(frozen=True)
class _EventRegistration:
    port: FacetTaskEvents
    token: str = field(default_factory=lambda: uuid.uuid4().hex)


@dataclass(frozen=True)
class _ToolBindings:
    generation: int
    tools: dict[str, _RegisteredTool]
    search_records: dict[str, dict[str, Any]]
    aliases: dict[str, frozenset[str]]
    expose_discovery_builtins: bool
    manageable: tuple[str, ...]
    dormant: tuple[dict[str, Any], ...]
    artifacts: FacetArtifactPort | None
    events: _EventRegistration | None
    reader: str
    controls: dict[str, Callbacks]
    probes: dict[str, Callable[[], bool]]
    managers: dict[str, int]
    projections: dict[str, FacetProjection]
    publications: dict[str, FacetPublication]
    observers: dict[str, FacetObserver]
    scopes: dict[str, FacetCallScope]
    deadlines: dict[str, FacetDeadline]
    deadline_ports: dict[str, tuple[PortKey[object], object]]
    bound_deadlines: tuple[tuple[FacetDeadline, object], ...]
    guides: dict[str, tuple[FacetDeveloperGuide, ...]]


@dataclass
class _RootToolSession:
    tool_observations: ToolObservations | None = field(default=None, kw_only=True)
    guides: dict[str, tuple[FacetDeveloperGuide, ...]] = field(default_factory=dict, kw_only=True)
    deadlines: dict[str, FacetDeadline] = field(default_factory=dict, kw_only=True)
    deadline_ports: dict[str, tuple[PortKey[object], object]] = field(default_factory=dict, kw_only=True)
    publications: dict[str, FacetPublication] = field(default_factory=dict, kw_only=True)
    observers: dict[str, FacetObserver] = field(default_factory=dict, kw_only=True)
    probes: dict[str, Callable[[], bool]] = field(default_factory=dict, kw_only=True)
    managers: dict[str, int] = field(default_factory=dict, kw_only=True)
    projections: dict[str, FacetProjection] = field(default_factory=dict, kw_only=True)
    controls: dict[str, Callbacks] = field(default_factory=dict, kw_only=True)
    root: Path
    owned_provider: str = ""
    service_providers: dict[str, _InstalledService] = field(default_factory=dict)
    installed_candidates: tuple[tuple[str, str, tuple[str, ...], bool], ...] = ()
    control_providers: set[str] = field(default_factory=set)
    extension_candidates: tuple[tuple[str, str, bool], ...] = ()
    base_execution: dict[str, _RegisteredTool] = field(default_factory=dict)
    base_records: dict[str, dict[str, Any]] = field(default_factory=dict)
    community_candidates: tuple[tuple[str, str, tuple[str, ...]], ...] = ()
    observation_entries: dict[str, tuple[str, str, tuple[str, ...]]] = field(default_factory=dict)
    observation_commits: dict[int, tuple[int, str]] = field(default_factory=dict)
    disabled_modules: frozenset[str] = frozenset()
    dormant: dict[str, list[dict[str, Any]]] = field(default_factory=dict)
    reload_scopes: dict[str, tuple[str, ...]] = field(default_factory=dict)
    generation: int = 1
    expose_discovery_builtins: bool = False
    tools: dict[str, _RegisteredTool] = field(default_factory=dict)
    lifecycle_events: deque[tuple[int, str]] = field(default_factory=lambda: deque(maxlen=256))
    deliveries: dict[str, FacetDeliveryHandle] = field(default_factory=dict)
    # The turns this facet has begun and not ended, and the scope it files a turn's data under.
    active_turns: dict[str, tuple[str, str, str, str] | None] = field(default_factory=dict)
    task_destinations: dict[str, dict[str, tuple[str, str, str, str]]] = field(default_factory=dict)
    delivery_reader: bool = False
    consent_enabled: bool = False
    presenters: dict[str, native_approval.Presentation | None] = field(default_factory=dict)
    approvals: dict[tuple[int, str, str], native_approval.Invocation] = field(default_factory=dict)
    reader: str = ""
    events: _EventRegistration | None = None
    artifacts: FacetArtifactPort | None = None
    scope: str = field(default_factory=lambda: f"facet-{uuid.uuid4().hex}")
    # An event loop of the session's own, on a thread of its own, started when a tool first needs one.
    loop: asyncio.AbstractEventLoop | None = None
    loop_thread: threading.Thread | None = None
    retiring_key: str | None = None
    tasks: set[asyncio.Task[None]] = field(default_factory=set)
    close_callbacks: dict[str, FacetCloser] = field(default_factory=dict)
    aliases: dict[str, frozenset[str]] = field(default_factory=dict)
    bindings: dict[int, _ToolBindings] = field(default_factory=dict)
    detachable: frozenset[str] = frozenset()
    original_direct: dict[str, frozenset[str]] = field(default_factory=dict)
    issued: int = 1
    pending_cleanup: dict[str, FacetCloser] = field(default_factory=dict)
    failed_stages: dict[int, str] = field(default_factory=dict)
    search_records: dict[str, dict[str, Any]] = field(default_factory=dict)


_LOCK = threading.Lock()
_SESSIONS: dict[str, _RootToolSession] = {}
# A root has one physical owner even before publication and during teardown.
_ROOT_CLAIMS: set[str] = set()
_RETIRING_LOOPS: dict[str, threading.Thread] = {}
_JOIN_TIMEOUT_SECONDS = 30.0


def _release_root(key: str) -> None:
    with _LOCK:
        _ROOT_CLAIMS.remove(key)


def _canonical_root(root: str) -> str:
    return str(Path(root).resolve())


def _installed_services(owner: _RootToolSession, modules: set[str]) -> dict[str, _InstalledService]:
    """Intersect resident eligibility and explicit requests with the installed package.

    Runtime manifests cannot select an import target or grant a service role.
    Check every binding before importing the first configured provider.
    """
    services: dict[str, _InstalledService] = {}
    seen: set[str] = set()
    for plugin_id, version, dependencies, controls in owner.installed_candidates:
        if not plugin_id or plugin_id in seen or not version:
            raise ValueError("invalid installed plugin identity")
        seen.add(plugin_id)
        if not plugin_id.isascii() or not plugin_id.isidentifier():
            continue  # Bundle IDs need not be Python package components.
        module = f"pal.plugins_builtin.{plugin_id}.native_tools"
        if module not in modules:
            continue
        manifest = files("pal.plugins_builtin").joinpath(plugin_id).joinpath("plugin.toml")
        with manifest.open("rb") as stream:
            record = tomllib.load(stream)
        producer = module == owner.owned_provider == "pal.plugins_builtin.bunshin.native_tools"
        # Memory's committed provider is checked by installed bootstrap.
        # Only tool-to-tool edges participate in facet reload ordering.
        dreaming = plugin_id == "dreaming"
        ports = ["core:control"] if controls else []
        if dreaming:
            if dependencies or not controls or version != "1.0.0" or record.get("reload_modules") != ["pal.memory.dreaming"]:
                raise ValueError("invalid installed dreaming contract")
            ports.extend(["memory:memory", "llm:llm", "l3.sqlite_vec_l3:provider:sqlite_vec_l3"])
        if (record.get("plugin_id") != plugin_id or record.get("module_id") != ("memory.dreaming" if dreaming else plugin_id)
                or record.get("version") != version or record.get("lifecycle_protocol") != "raii.v1"
                or record.get("requires_plugins", []) != (["sqlite_vec_l3"] if dreaming else list(dependencies))
                or (producer and not controls)
                or record.get("requires_ports", []) != ports
                or "channel" in record or "native_memory" in record):
            raise ValueError("incompatible installed tool service")
        # The resident supplies dependency order. Never add a missing
        # module or trust a runtime manifest to select extra imports.
        for dep in dependencies:
            required = f"pal.plugins_builtin.{dep}.native_tools"
            if required not in owner.reload_scopes or (
                required in owner.disabled_modules and module not in owner.disabled_modules
            ):
                raise ValueError("missing or unordered installed tool dependency")
        scope = record.get("reload_modules", [])
        package = f"pal.plugins_builtin.{plugin_id}"
        owned = (package, "pal.memory.dreaming" if dreaming else f"pal.{plugin_id}")
        if not isinstance(scope, list) or any(
                not isinstance(prefix, str) or not any(prefix == name or prefix.startswith(name + ".") for name in owned)
                or any(not part.isidentifier() for part in prefix.split(".")) for prefix in scope):
            raise ValueError("invalid installed reload scope")
        if controls:
            owner.control_providers.add(module)
        owner.reload_scopes[module] = (package, *scope)
        if "native_tools" not in record:
            continue
        spec = record["native_tools"]
        if (not isinstance(spec, dict) or spec.get("registration") != "service.v1"
                or spec.keys() - {"registration", "publish_captures", "isolated_transform", "turn_destinations"}):
            raise ValueError("invalid installed tool registration")
        publish = spec.get("publish_captures", False)
        if type(publish) is not bool:
            raise ValueError("invalid capture publication declaration")
        transform = None
        if "isolated_transform" in spec:
            route = spec["isolated_transform"]
            if (not isinstance(route, dict) or route.keys() != {"alias", "canonical", "output_tokens", "temperature"}
                    or any(type(v) is not str or not v or v.strip() != v for v in (route["alias"], route["canonical"]))
                    or type(route["output_tokens"]) is not int or not 1 <= route["output_tokens"] <= 65535
                    or type(route["temperature"]) not in (int, float) or not 0 <= route["temperature"] <= 2):
                raise ValueError("invalid isolated transform declaration")
            transform = _TransformBinding(route["alias"], route["canonical"], route["output_tokens"], float(route["temperature"]))
        readers = spec.get("turn_destinations", [])
        if not isinstance(readers, list) or any(type(item) is not str or not item for item in readers):
            raise ValueError("invalid turn destination declarations")
        services[module] = _InstalledService(frozenset(readers), publish, transform)
    return services


def _load_provider(entry: str) -> Any:
    module = importlib.import_module(entry)
    version = vars(module).get("PAL_TOOL_FACET_API")
    if type(version) is not int or version != 3:
        raise NativeFacetVersionError(f"{entry} requires PAL_TOOL_FACET_API = 3 (found {version!r})")
    return module


class NativeFacetVersionError(ValueError):
    """Incompatible callbacks must never reach registration."""


def _mount_observer(session: _RootToolSession, entry: str) -> None:
    from pal.plugins.native_observer import ObservationScope
    from pal.plugins_builtin.emotion_contract import publish_renderer

    source, version, dependencies = session.observation_entries[entry]
    if any(not any(mount in session.aliases for mount in
                   (f"pal.plugins_builtin.{dep}.native_tools", f"pal.community.{dep}.native_tools"))
           for dep in dependencies):
        raise ValueError("observer dependency not active")
    scope = ObservationScope(session.root, entry.split(".")[2], source, version, dependencies)
    session.close_callbacks[entry] = scope
    scope.prepare()
    session.aliases[entry] = frozenset()
    if scope.receivers is not None:
        session.publications[entry] = publish_renderer(scope.receivers)


_BASE = "pal.execution.native_tools"
_ENHANCED = "pal_shell_native.native_tools"
_OVERRIDE = "pal.community.remote.native_tools"


def _mount_override(session: _RootToolSession) -> None:
    # Both installed eligibility and the explicit module selection are
    # required. A manifest cannot name Python to import or add direct tools.
    if not session.base_execution or _OVERRIDE not in session.reload_scopes:
        raise NativeFacetVersionError("missing execution extension grant")
    for alias in session.base_execution:
        session.tools.pop(alias)
        session.search_records.pop(alias, None)
    session.aliases[_BASE] -= frozenset(session.base_execution)
    directory = session.root / "plugins/community/remote"
    manifest = directory / "plugin.toml"
    version, = (v for name, v, _ in session.extension_candidates if name == "remote")
    if manifest.resolve(strict=True) != manifest:
        raise NativeFacetVersionError("invalid execution extension manifest path")
    with manifest.open("rb") as source:
        identity = tomllib.load(source)
    if (identity.get("plugin_id") != "remote" or identity.get("version") != version
            or identity.get("module_id") != "remote" or identity.get("entrypoint") != "pal_shell_native.plugin"
            or identity.get("requires_plugins") != [] or identity.get("lifecycle_protocol") != "raii.v1"
            or identity.get("requires_ports") != ["execution:extensions", "core:control"]
            or identity.get("reload_modules") != list(session.reload_scopes[_OVERRIDE])):
        raise NativeFacetVersionError("execution extension identity changed; reconcile the installed package")
    with registration_imports(_ENHANCED, session.reload_scopes[_OVERRIDE], directory=directory):
        module = _load_provider(_ENHANCED)
        local = {alias: (tool.descriptor, tool.handler) for alias, tool in session.base_execution.items()
                 if alias in {"read_file", "edit_file", "write_file"}}
        _mount_provider(session, _OVERRIDE, partial(module.register_native_tools, local_files=local))
    direct = {alias for alias in session.aliases[_OVERRIDE] if session.tools[alias].descriptor.mode == "direct"}
    if direct != session.base_execution.keys() or _OVERRIDE not in session.probes:
        raise NativeFacetVersionError("execution extension lacks its complete direct surface or idle probe")


def _open_execution(session: _RootToolSession, enabled: bool) -> None:
    if (session.root / "role_pack.json").is_file() or _BASE in session.aliases or _OVERRIDE in session.aliases:
        raise NativeFacetVersionError("invalid resident execution extension scope")
    _mount_provider(session, _BASE, _load_provider(_BASE).register_native_tools)
    session.base_execution = {name: session.tools[name] for name in session.aliases[_BASE]
                              if session.tools[name].descriptor.mode == "direct"}
    session.base_records = {name: session.search_records[name] for name in session.base_execution if name in session.search_records}
    session.reload_scopes[_OVERRIDE] = ("pal_shell_native", "pal_shell_remote", "pal_shell_contracts")
    # Reserve the existing turn consent and observation ports at cold open.
    # No approval is granted by having a port.
    session.delivery_reader = session.consent_enabled = session.expose_discovery_builtins = True
    if enabled:
        _mount_override(session)
    else:
        session.dormant[_OVERRIDE] = []


def _load_declared_providers(session: _RootToolSession) -> None:
    """Load optional per-root declarative Python tool provider modules.

    A runtime root may provide ``config/native_tool_providers.json`` listing
    Python provider modules (each exporting ``register_native_tools(register, root)``).
    Missing file is normal for pure-native runtimes with zero Python tools.
    """
    manifest_path = session.root / "config" / "native_tool_providers.json"
    try:
        manifest_path.lstat()
    except FileNotFoundError:
        return
    if not stat.S_ISREG(manifest_path.stat().st_mode):
        raise ValueError("native_tool_providers.json must be a regular file")
    raw = json.loads(manifest_path.read_text(encoding="utf-8"))
    if not isinstance(raw, dict):
        raise ValueError("native_tool_providers.json must be a JSON object")
    discovery = raw.get("expose_discovery_builtins", False)
    if not isinstance(discovery, bool):
        raise ValueError("native_tool_providers.json 'expose_discovery_builtins' must be a boolean")
    if discovery:
        session.expose_discovery_builtins = True
    modules = raw.get("modules", [])
    if not isinstance(modules, list):
        raise ValueError("native_tool_providers.json 'modules' must be a list")

    if any(not isinstance(entry, str) or not entry.strip() for entry in modules):
        raise ValueError("invalid provider module name in native_tool_providers.json")
    modules = [entry.strip() for entry in modules]
    if len(set(modules)) != len(modules):
        raise ValueError("duplicate provider module")
    if session.installed_candidates:
        session.service_providers = _installed_services(session, set(modules))
        if any(service.turn_destinations for service in session.service_providers.values()):
            session.delivery_reader = True
        if session.owned_provider in session.service_providers:
            raise ValueError("conflicting tool service owners")
        if any(deps for _, _, deps, _ in session.installed_candidates):
            ordered = iter(session.reload_scopes)
            modules = [next(ordered) if entry in session.reload_scopes else entry for entry in modules]
    extension = [enabled for name, _, enabled in session.extension_candidates if name == "remote"]
    if _ENHANCED in modules and not extension and vars(sys).get("_pal_language_image") is not None:
        raise NativeFacetVersionError("enhanced execution requires an installed extension grant")
    if extension and _ENHANCED in modules and (_BASE in modules or len(extension) != 1):
        raise NativeFacetVersionError("conflicting execution providers")
    for entry in modules:
        if entry == _ENHANCED and extension:
            _open_execution(session, extension[0])
            continue
        if entry in session.disabled_modules:
            # A disabled provider is never imported. Its packaged declarations
            # reserve the frozen direct slots without publishing dispatch.
            if entry == session.owned_provider:
                session.delivery_reader = True
            surface = files("pal.plugins_builtin").joinpath(entry.split(".")[2]).joinpath("native_direct.json")
            if surface.is_file():
                rows = json.loads(surface.read_text(encoding="utf-8"))
                if not isinstance(rows, list) or any(
                        not isinstance(row, dict) or not isinstance(row.get("alias"), str) for row in rows):
                    raise ValueError("invalid dormant plugin surface")
                session.dormant[entry] = rows
                session.expose_discovery_builtins = True
            continue
        mod = _load_provider(entry)
        # Only the exact installed provider selected by bootstrap can own
        # its runtime. Evaluation and ordinary discovery borrow existing ports.
        if entry == session.owned_provider:
            fn = mod.register_owned_native_tools
        elif entry in session.service_providers:
            fn = mod.register_service_native_tools
        else:
            fn = mod.register_native_tools
        if not callable(fn):
            raise ValueError(f"tool provider module {entry!r} has an invalid registration function")
        _mount_provider(session, entry, fn)
    isolated_modules = raw.get("isolated_modules", [])
    if not isinstance(isolated_modules, list):
        raise ValueError("native_tool_providers.json 'isolated_modules' must be a list")
    if any(not isinstance(entry, str) or not entry.strip() for entry in isolated_modules):
        raise ValueError("invalid isolated provider module name in native_tool_providers.json")
    isolated_modules = [entry.strip() for entry in isolated_modules]
    if len(set(isolated_modules)) != len(isolated_modules) or set(isolated_modules) & set(modules):
        raise ValueError("duplicate isolated provider module")
    if isolated_modules:
        from pal.plugins.native_observer import IsolatedToolProvider

        def _adapt_isolated(provider: IsolatedToolProvider) -> Callable[..., FacetToolSession]:
            def _register(
                register: Callable[[FacetToolDescriptor, FacetToolHandler], None],
                _runtime_root: Path,
                set_approval_policy: Callable[[FacetApprovalPolicy], None],
            ) -> FacetToolSession:
                set_approval_policy(lambda _desc, _args, _ctx: False)
                for row in provider.declared_tools:
                    if str(row.get("consent") or "none") != "none":
                        raise ValueError("isolated community tool cannot claim consent authority")
                    descriptor = FacetToolDescriptor(
                        is_parallel_safe=row["is_parallel_safe"], lifecycle_access=row["lifecycle_access"], alias=str(row["alias"]),
                        canonical=str(row["canonical"]),
                        description=str(row["description"]),
                        input_schema=dict(row["input_schema"]),
                        mode=str(row.get("mode") or "indirect"),
                        domain=str(row.get("domain") or ""),
                        summary=str(row.get("summary") or ""),
                        tags=tuple(str(t) for t in (row.get("tags") or ())),
                        provider_id=str(row.get("provider_id") or "python.plugin"),
                        requires_approval=bool(row.get("requires_approval", False)),
                        consent="none",
                        namespace=str(row.get("namespace") or ""),
                        family=str(row.get("family") or ""),
                        module_id=str(row.get("module_id") or "python"),
                        provider_schema=row.get("provider_schema"),
                        output_schema=row.get("output_schema"),
                        next_tool_hints=tuple((name, when) for name, when in row.get("next_tool_hints", ())),
                        echo_tag=row.get("echo_tag", ""),
                        context_purpose=row.get("context_purpose", "tool_output"),
                    )
                    alias = descriptor.alias
                    provider_id = descriptor.provider_id

                    async def _invoke_remote(
                        parsed_args: dict[str, Any],
                        ctx: dict[str, Any],
                        *,
                        _alias: str = alias,
                        _provider_id: str = provider_id,
                    ) -> FacetToolOutcome:
                        scope_val = turn_scope(str(session.root), ctx.get("turn_id"))
                        reply = await provider.invoke_tool(_alias, parsed_args, ctx, scope_val)
                        if not reply.get("ok"):
                            return FacetToolOutcome(
                                ok=False,
                                content=str(reply.get("error") or f"isolated tool {_alias} unavailable"),
                                receipt=(FacetReceipt("rejected", EffectOutcome.NOT_STARTED, RetryDirective.SAFE)
                                         if reply.get("not_started") is True else
                                         FacetReceipt("failed", EffectOutcome.UNKNOWN, RetryDirective.RECONCILE_FIRST)),
                                status="error",
                                provider_id=_provider_id,
                            )
                        raw_out = reply.get("outcome") or {}
                        contexts = tuple(
                            FacetToolContext(
                                content=str(item["content"]),
                                semantic_kind=str(item["semantic_kind"]),
                                metadata=dict(item.get("metadata") or {}),
                                artifact_ids=tuple(str(a) for a in (item.get("artifact_ids") or ())),
                            )
                            for item in (raw_out.get("contexts") or ())
                        )
                        receipt = None
                        raw_receipt = raw_out.get("receipt")
                        if isinstance(raw_receipt, dict):
                            kind = cast(Literal["complete", "failed", "rejected"], str(raw_receipt["kind"]))
                            effect = EffectOutcome(str(raw_receipt["effect"]))
                            retry_val = raw_receipt.get("retry")
                            retry = RetryDirective(str(retry_val)) if retry_val is not None else None
                            receipt = FacetReceipt(kind=kind, effect=effect, retry=retry)
                        delivery = None
                        token = raw_out.get("delivery_token")
                        if isinstance(token, str) and token:
                            async def _commit(_tok: str = token) -> bool:
                                return await provider.settle_delivery(_tok, "commit")

                            async def _abort(_tok: str = token) -> None:
                                await provider.settle_delivery(_tok, "abort")

                            async def _ack(_tok: str = token) -> None:
                                await provider.settle_delivery(_tok, "acknowledge")

                            delivery = FacetDeliveryHandle(commit=_commit, abort=_abort, acknowledge=_ack)
                        return FacetToolOutcome(
                            ok=bool(raw_out.get("ok", False)),
                            content=str(raw_out.get("content") or ""),
                            structured=raw_out.get("structured"),
                            status=str(raw_out.get("status") or ""),
                            provider_id=str(raw_out.get("provider_id") or _provider_id),
                            stop_after_batch=bool(raw_out.get("stop_after_batch", False)),
                            finalization_required=bool(raw_out.get("finalization_required", False)),
                            stagnation_structured_json=raw_out.get("stagnation_structured_json"),
                            stagnation_text=raw_out.get("stagnation_text"),
                            delivery=delivery,
                            contexts=contexts,
                            receipt=receipt,
                            affordances=tuple(raw_out.get("affordances") or ()),
                            meta=raw_out.get("meta", ""),
                            model_metadata=dict(raw_out.get("model_metadata") or {}),
                        )

                    register(descriptor, _invoke_remote)

                guides = tuple(
                    FacetDeveloperGuide(
                        section=str(g["section"]),
                        title=str(g["title"]),
                        text=str(g["text"]),
                        priority=int(g["priority"]),
                    )
                    for g in provider.developer_guides
                )
                return FacetToolSession(
                    close=provider,
                    search_records=provider.search_records,
                    developer_guides=guides,
                )

            return _register

        for entry in isolated_modules:
            provider = IsolatedToolProvider(session.root, entry)
            try:
                provider.prepare()
                _mount_provider(session, entry, _adapt_isolated(provider))
            except Exception as error:
                logging.getLogger(__name__).error(
                    "Isolated community tool provider %s failed to start (%s); skipping",
                    entry,
                    type(error).__name__,
                )
                session.close_callbacks.pop(entry, None)
                session.aliases.pop(entry, None)
                try:
                    provider.close_sync()
                except Exception as close_error:
                    logging.getLogger(__name__).error(
                        "Isolated community tool provider %s cleanup failed (%s)",
                        entry,
                        type(close_error).__name__,
                    )
    # A manifest alone cannot authorize an import. Only an explicit local
    # binding matching the resident roster grants this event-only scope.
    requested = raw.get("observation_plugins", {})
    if not isinstance(requested, dict) or any(
            type(name) is not str or not name.isascii() or not name.isidentifier()
            or type(source) is not str or not source.isascii() or not source.isidentifier()
            for name, source in requested.items()):
        raise ValueError("invalid observer bindings")
    for name, version, deps in session.community_candidates:
        if name not in requested:
            continue
        entry = f"pal.community.{name}.native_tools"
        if entry in modules or entry in session.observation_entries:
            raise ValueError("duplicate observer binding")
        session.observation_entries[entry] = (requested[name], version, deps)
        session.reload_scopes[entry] = ()
        if entry in session.disabled_modules:
            session.dormant[entry] = []
        else:
            try:
                _mount_observer(session, entry)
            except Exception as error:
                logging.getLogger(__name__).error(
                    "Community observer %s failed to start (%s); leaving detached",
                    name,
                    type(error).__name__,
                )
                failed_scope = session.close_callbacks.pop(entry, None)
                session.aliases.pop(entry, None)
                session.publications.pop(entry, None)
                if failed_scope is not None:
                    try:
                        failed_scope.close_sync()
                    except Exception as close_error:
                        logging.getLogger(__name__).error(
                            "Community observer %s rollback cleanup failed (%s)",
                            name,
                            type(close_error).__name__,
                        )
                session.dormant[entry] = []
    if len(session.observation_entries) != len(requested):
        raise ValueError("observer outside resident roster")
    _bind_artifact_consumers(session)


def _check_execution_surface(root: Path, pending: dict[str, tuple[FacetToolDescriptor, FacetToolHandler]]) -> None:
    # Role packs can expose a subset. Compare only the frozen model projection,
    # never output schemas, search records, runtime hints or delivery state.
    if not any(desc.module_id == "execution" for desc, _ in pending.values()):
        return
    resource = files("pal.execution").joinpath("native_direct.json")
    rows = json.loads(resource.read_text(encoding="utf-8"))
    expected = {row["alias"] for row in rows}
    actual = {desc.alias for desc, _ in pending.values()
              if desc.module_id == "execution" and desc.mode == "direct" and not desc.inspect_registry}
    if actual - expected:
        raise NativeFacetVersionError("unexpected execution tool on frozen direct surface")
    restricted = (root / "role_pack.json").is_file()
    for row in rows:
        alias = row["alias"]
        if alias not in pending:
            if restricted:
                continue
            raise NativeFacetVersionError(f"missing frozen execution tool: {alias}")
        desc, _ = pending[alias]
        if (desc.mode != "direct" or desc.module_id != "execution"
                or desc.canonical != row["canonical"] or desc.description != row["description"]
                or json.dumps(desc.provider_schema, ensure_ascii=False) != json.dumps(row["input_schema"], ensure_ascii=False)):
            raise NativeFacetVersionError(f"frozen execution tool contract changed: {alias}")


def _mount_provider(session: _RootToolSession, entry: str, fn: Callable[..., Any], *, refreshing: bool = False) -> None:
    owner = threading.get_ident()
    active = True
    pending: dict[str, tuple[FacetToolDescriptor, FacetToolHandler]] = {}
    policy: FacetApprovalPolicy | None = None

    def check_scope() -> None:
        if not active or threading.get_ident() != owner:
            raise RuntimeError("outside provider registration scope")

    def register(descriptor: FacetToolDescriptor, handler: FacetToolHandler) -> None:
        check_scope()
        if type(descriptor) is not FacetToolDescriptor or not callable(handler):
            raise ValueError("invalid tool registration")
        if type(descriptor.context_purpose) is not str or descriptor.context_purpose not in ("tool_output", "prompt_context"):
            raise ValueError("invalid tool context purpose")
        tag = descriptor.echo_tag
        if type(tag) is not str or len(tag) > 64 or any(c not in "abcdefghijklmnopqrstuvwxyz0123456789_.-" for c in tag):
            raise ValueError("invalid public echo tag")
        if type(descriptor.requires_approval) is not bool or type(descriptor.inspect_registry) is not bool:
            raise ValueError("invalid tool authority flags")
        if type(descriptor.consent) is not str or descriptor.consent not in ("none", "on_request", "required"):
            raise ValueError("invalid execution consent mode")
        if descriptor.consent != "none":
            if descriptor.inspect_registry or descriptor.resident_management or descriptor.resident_recall or descriptor.resident_mutation:
                raise ValueError("resident-only routes cannot consume a plugin consent request")
            session.consent_enabled = True
            session.delivery_reader = True
        if descriptor.mode not in {"direct", "indirect"}:
            raise ValueError("invalid tool visibility")
        if descriptor.inspect_registry and (
            entry != "pal.execution.native_tools" or descriptor.requires_approval
            or descriptor.provider_id != "builtin:execution" or descriptor.mode != "indirect"
        ):
            raise ValueError("invalid native registry inspection owner")
        if type(descriptor.resident_management) is not bool or (descriptor.resident_management and (
            entry != "pal.plugins.native_tools" or descriptor.requires_approval
            or descriptor.provider_id != "builtin:plugins" or descriptor.mode != "indirect"
            or descriptor.alias != "manage_plugin" or descriptor.canonical != "op_plugin_mgmt_manage"
            or descriptor.module_id != "plugins"
        )):
            raise ValueError("invalid resident plugin management owner")
        if type(descriptor.resident_recall) is not bool or (descriptor.resident_recall and (
            entry != "pal.plugins_builtin.memory.native_tools" or descriptor.requires_approval
            or descriptor.provider_id != "builtin:memory" or descriptor.mode != "direct"
            or descriptor.alias != "recall_memory" or descriptor.canonical != "op_memory_recall"
        )):
            raise ValueError("invalid resident recall owner")
        if type(descriptor.resident_mutation) is not bool or (descriptor.resident_mutation and (
            entry != "pal.plugins_builtin.memory.native_mutations" or descriptor.requires_approval
            or descriptor.provider_id != "builtin:memory" or descriptor.mode != "direct"
            or (descriptor.alias, descriptor.canonical) not in {
                ("remember_memory", "op_memory_write"), ("update_memory", "op_memory_update"),
                ("forget_memory", "op_memory_delete"),
            }
        )):
            raise ValueError("invalid resident mutation owner")
        if descriptor.alias in pending:
            raise ValueError(f"duplicate tool alias: {descriptor.alias}")
        if descriptor.provider_schema is not None and not isinstance(descriptor.provider_schema, dict):
            raise ValueError("invalid provider schema")
        if descriptor.output_schema is not None and not isinstance(descriptor.output_schema, dict):
            raise ValueError("invalid tool output schema")
        snapshot = replace(
            descriptor, output_schema=json.loads(json.dumps(descriptor.output_schema, allow_nan=False)),
            provider_schema=json.loads(json.dumps(descriptor.provider_schema, allow_nan=False)),
            input_schema=json.loads(json.dumps(descriptor.input_schema, allow_nan=False)),
            tags=tuple(descriptor.tags),
            next_tool_hints=tuple((name, when) for name, when in descriptor.next_tool_hints),
        )
        pending[descriptor.alias] = (snapshot, handler)

    def set_approval_policy(value: FacetApprovalPolicy) -> None:
        nonlocal policy
        check_scope()
        if not callable(value) or policy is not None:
            raise ValueError("invalid or duplicate approval policy")
        policy = value

    root_key, scope = str(session.root), session.scope
    reader = uuid.uuid4().hex if entry == session.owned_provider else ""

    def capture_delivery(turn_id: str, requested: str = "") -> dict[str, Any]:
        # Bind the permission to this exact attachment. A retained facade
        # must never read a later session that reused the same root and ID.
        if active:
            raise RuntimeError("turn delivery is unavailable during registration")
        with _LOCK:
            current = _SESSIONS.get(root_key)
            route = None
            if current is not None and current.scope == scope and reader and any(
                table.reader == reader for table in current.bindings.values()
            ):
                route = current.active_turns.get(turn_id)
            if route is not None and requested and requested != route[0] and current is not None:
                route = current.task_destinations.get(turn_id, {}).get(requested)
                if route is None or not route[3]:
                    raise ValueError("channel has no admitted default task destination")
        if route is None:
            raise RuntimeError("turn delivery binding is unavailable")
        endpoint, channel, target, control_scope = route
        reply = json.loads(target)
        if not isinstance(reply, dict) or not reply:
            raise ValueError("turn reply target is unavailable")
        return {"channel_id": endpoint, "channel_kind": channel, "reply_target": reply, "control_scope_key": control_scope}

    try:
        if refreshing:
            result = fn(register)
        elif entry == session.owned_provider:
            session.reader = reader
            result = fn(register, session.root, set_approval_policy, capture_delivery)
            session.delivery_reader = True
        else:
            result = fn(register, session.root, set_approval_policy)
    finally:
        active = False
    closer = result.close if isinstance(result, FacetToolSession) else result
    if callable(closer):
        session.close_callbacks[entry] = closer
    _check_execution_surface(session.root, pending)
    if refreshing and (
        not isinstance(result, FacetToolSession) or result.close is not None or result.projection is None
        or result.projection.aliases != pending.keys() or result.events is not None or result.artifacts is not None
        or result.deadline is not None or result.deadline_port is not None
        or result.observer is not None or result.control_commands or result.control_action_handlers or result.control_interactions
    ):
        raise ValueError("projection may only replace tool handlers")
    if pending.keys() & session.tools.keys():
        raise ValueError("duplicate tool alias across providers")
    consumers = {}
    if isinstance(result, FacetToolSession):
        if result.probe_idle is not None:
            if refreshing or not callable(result.probe_idle) or not callable(closer):
                raise ValueError("an idle probe requires a retiring attachment")
            session.probes[entry] = result.probe_idle
        if result.manager_pid is not None:
            if (refreshing or not callable(closer) or type(result.manager_pid) is not int or result.manager_pid <= 1
                    or not ((entry == _OVERRIDE and session.base_execution)
                            or (entry.startswith("pal.plugins_builtin.")
                                and (entry in session.service_providers or entry == session.owned_provider)))):
                raise ValueError("invalid installed Manager owner")
            session.managers[entry] = result.manager_pid
        if type(result.developer_guides) is not tuple or len(result.developer_guides) > 64:
            raise ValueError("invalid developer guides")
        if result.developer_guides:
            # Only packaged tool registrations may supply static guidance.
            parts = entry.split(".")
            if (refreshing or not pending or len(parts) != 4 or parts[:2] != ["pal", "plugins_builtin"]
                    or not parts[2].isidentifier() or parts[3] != "native_tools"
                    or not all(desc.module_id == parts[2] for desc, _ in pending.values())):
                raise ValueError("developer guides require an installed tool owner")
            for guide in result.developer_guides:
                if (type(guide) is not FacetDeveloperGuide or type(guide.priority) is not int
                        or not 0 <= guide.priority <= 100 or any(
                            type(text) is not str or not text.strip() or "\0" in text or len(text.encode()) > 16384
                            for text in (guide.section, guide.title, guide.text))):
                    raise ValueError("invalid developer guide")
            session.guides[entry] = tuple(result.developer_guides)
        if result.review_tool is not None and (result.review_wake is None or not callable(result.review_tool)):
            raise ValueError("review operations require a mounted review service")
        if result.review_wake is not None and (entry not in session.service_providers or not result.control_action_handlers or not callable(result.review_wake)):
            raise ValueError("review deadlines require an installed service action")
        if result.control_commands or result.control_action_handlers or result.control_interactions:
            if entry not in session.control_providers:
                raise ValueError("human controls require the installed core:control port")
            from pal.plugins.native_controls import Callbacks
            session.controls[entry] = Callbacks(session.generation, tuple(result.control_commands),
                                                tuple(result.control_action_handlers.items()), tuple(result.control_interactions), result.review_wake,
                                                result.review_tool)
        if result.publication is not None or result.observer is not None:
            if entry not in session.service_providers:
                raise ValueError("publications require an installed service")
        if result.publication is not None:
            value = result.publication
            if (not isinstance(value, FacetPublication) or type(value.topic) is not str
                    or not value.topic or type(value.payload) is not str):
                raise ValueError("invalid service publication")
            session.publications[entry] = value
        if result.observer is not None:
            observer = result.observer
            if (not isinstance(observer, FacetObserver) or type(observer.topic) is not str
                    or not observer.topic or not callable(observer.bind)):
                raise ValueError("invalid service observer")
            session.observers[entry] = observer
        projection = result.projection
        if projection is not None:
            if (entry not in session.service_providers or entry in {session.owned_provider, _ARTIFACT_PROVIDER}
                    or not isinstance(projection, FacetProjection) or type(projection.aliases) is not frozenset
                    or not projection.aliases <= pending.keys() or not callable(projection.refresh)
                    or any(pending[a][0].requires_approval for a in projection.aliases)):
                raise ValueError("invalid service projection")
            session.projections[entry] = projection
        consumers = dict(result.artifact_consumers)
        if result.artifact_consumer is not None:
            alias, bind = result.artifact_consumer
            if alias in consumers:
                raise ValueError("duplicate artifact consumer attachment")
            consumers[alias] = bind
        if consumers and (entry not in session.service_providers or any(
            alias not in pending or not callable(bind) for alias, bind in consumers.items()
        )):
            raise ValueError("invalid artifact consumer attachment")
        if result.artifacts is not None:
            if (entry != _ARTIFACT_PROVIDER or session.artifacts is not None
                    or not isinstance(result.artifacts, FacetArtifactPort)
                    or not callable(result.artifacts.import_stored) or not callable(result.artifacts.custody)
                    or not callable(result.artifacts.info_for_turn)
                    or (result.artifacts.receive is not None and not callable(result.artifacts.receive))):
                raise ValueError("invalid artifact owner attachment")
            session.artifacts = result.artifacts
        if result.deadline_port is not None:
            key, port = result.deadline_port
            if ((entry != session.owned_provider and entry not in session.service_providers)
                    or entry in session.deadline_ports or not isinstance(key, PortKey)
                    or entry != f"pal.plugins_builtin.{key.name.partition(':')[0]}.native_tools"):
                raise ValueError("invalid deadline port owner")
            key.validate(port)
            session.deadline_ports[entry] = result.deadline_port
        if result.deadline is not None:
            task = result.deadline
            if (entry not in session.service_providers or not isinstance(task, FacetDeadline)
                    or not isinstance(task.requires, PortKey) or not callable(task.invoke) or not callable(task.scope)
                    or not isinstance(task.writes, frozenset) or not task.writes.issubset(pending)
                    or result.observer is not None):
                raise ValueError("invalid service deadline")
            session.deadlines[entry] = task
        if result.events is not None:
            if entry != session.owned_provider or session.events is not None or (
                type(result.events.descriptor) is not int or not 0 <= result.events.descriptor < 2**31
            ):
                raise ValueError("invalid event producer attachment")
            session.events = _EventRegistration(result.events)
        for alias, record in result.search_records.items():
            if alias not in pending:
                raise ValueError(f"search record outside provider: {alias}")
            session.search_records[alias] = json.loads(json.dumps(dict(record)))
    session.aliases[entry] = frozenset(pending)
    service = session.service_providers.get(entry, _InstalledService())
    if not refreshing and not service.turn_destinations.issubset(pending):
        raise ValueError("unbound turn destination declaration")
    if service.transform is not None:
        target = pending.get(service.transform.alias)
        if target is None or target[0].canonical != service.transform.canonical or target[0].mode != "indirect":
            raise ValueError("isolated transform requires an exact indirect tool binding")
    for alias, (descriptor, handler) in pending.items():
        background_reader = (
            entry == session.owned_provider == "pal.plugins_builtin.bunshin.native_tools"
            and alias == "read_bunshin_task_result" and descriptor.canonical == "op_bunshin_read_task_result"
        )
        transform = service.transform if service.transform and service.transform.alias == alias else None
        session.tools[alias] = _RegisteredTool(
            descriptor, handler, policy, background_reader, service.publish_captures, transform,
            _ArtifactConsumer(handler, consumers[alias]) if alias in consumers else None,
            alias in service.turn_destinations,
            isinstance(result, FacetToolSession) and result.observations,
        )


def _bind_artifact_consumers(session: _RootToolSession) -> None:
    # Replace only the staged callbacks. Old calls and their delivery receipts
    # keep their exact producer while the resident drains that generation.
    for alias, tool in session.tools.items():
        consumer = tool.artifact_consumer
        if consumer is None:
            continue
        handler = consumer.bind(session.artifacts, deepcopy(tool.descriptor)) if session.artifacts else consumer.unbound
        if not callable(handler):
            raise ValueError("invalid artifact consumer handler")
        session.tools[alias] = replace(tool, handler=handler)


def _has_contribution(session: _RootToolSession, entry: str) -> bool:
    # A service may only publish to another plugin, without any model aliases.
    return bool(session.aliases[entry]) or entry in session.controls or entry in session.publications or entry in session.observation_entries


def open_tool_facet(root: str, owned_provider: str = "") -> int:
    return open_installed_tool_facet(root, owned_provider, ())


def open_installed_tool_facet(
    root: str, owned_provider: str, candidates: tuple[tuple[str, str] | tuple[str, str, bool] | tuple[str, str, bool, tuple[str, ...]]
                                                | tuple[str, str, bool, tuple[str, ...], bool]
                                                | tuple[str, str, bool, tuple[str, ...], bool, bool]
                                                | tuple[str, str, bool, tuple[str, ...], bool, bool, bool], ...],
) -> int:
    if (type(candidates) is not tuple or any(
            type(row) is not tuple or len(row) not in (2, 3, 4, 5, 6, 7) or type(row[0]) is not str or type(row[1]) is not str
            or (len(row) >= 3 and type(row[2]) is not bool)
            or (len(row) >= 5 and type(row[4]) is not bool)
            or (len(row) == 7 and (row[6] is not True or row[5] is not False or row[4] is not False or row[3] != ()))
            or (len(row) == 6 and (type(row[5]) is not bool or (row[5] and row[4])))
            or (len(row) >= 4 and (type(row[3]) is not tuple or any(type(dep) is not str or not dep for dep in row[3])))
            for row in candidates)):
        return 1
    extensions = tuple((row[0], row[1], row[2]) for row in candidates if len(row) == 7)
    candidates = tuple(row for row in candidates if len(row) != 7)
    community = tuple((row[0], row[1], row[3]) for row in candidates if len(row) == 6 and row[5])
    disabled_observers = {f"pal.community.{row[0]}.native_tools" for row in candidates if len(row) == 6 and row[5] and not row[2]}
    candidates = tuple(row[:5] for row in candidates if len(row) < 6 or not row[5])
    declarations = tuple((row[0], row[1], row[3] if len(row) >= 4 else (),
                          row[4] if len(row) == 5 else (row[0] == "bunshin" and owned_provider == "pal.plugins_builtin.bunshin.native_tools"))
                         for row in candidates)
    disabled = frozenset(f"pal.plugins_builtin.{row[0]}.native_tools" for row in candidates if len(row) >= 3 and not row[2]) | disabled_observers
    try:
        key = _canonical_root(root)
    except Exception as exc:
        logging.getLogger(__name__).error("Native tool facet root invalid (%s)", type(exc).__name__)
        return 1
    with _LOCK:
        if key in _ROOT_CLAIMS:
            return 1
        if key in _SESSIONS:
            current = _SESSIONS[key]
            if (current.extension_candidates != extensions or current.community_candidates != community or (current.owned_provider, current.installed_candidates, current.disabled_modules) != (owned_provider, declarations, disabled)):
                return 1
            return 0
        session = _RootToolSession(root=Path(key), owned_provider=owned_provider, installed_candidates=declarations, extension_candidates=extensions, community_candidates=community, disabled_modules=disabled)
        _ROOT_CLAIMS.add(key)
    # Imports, registration and rollback can call other facets. Never hold
    # the directory lock over provider code or expose a partial generation.
    try:
        _load_declared_providers(session)
        session.detachable = frozenset(
            entry for entry, aliases in session.aliases.items()
            if (entry != session.owned_provider or (entry in session.reload_scopes and session.events is not None))
            and _has_contribution(session, entry)
            and all(_detachable_tool(session.tools[alias]) for alias in aliases)
        ) | frozenset(session.dormant)
        session.bindings[1] = _bindings(session)
        session.original_direct = {
            entry: frozenset(alias for alias in aliases if session.tools[alias].descriptor.mode == "direct")
            for entry, aliases in session.aliases.items()
        }
        session.original_direct.update({
            entry: frozenset(row["alias"] for row in rows) for entry, rows in session.dormant.items()
        })
        if session.base_execution:
            session.original_direct[_OVERRIDE] = frozenset(session.base_execution)
        session.guides = {}
        session.publications = {}
        session.observers = {}
        session.probes = {}
        session.managers = {}
        session.projections = {}
        session.controls = {}
        session.artifacts = None  # The generation owns the producer.
        session.events = None
        session.deadline_ports = {}
        session.deadlines = {}
        session.reader = ""
        for entry in session.observation_entries:
            if entry in session.aliases:
                session.close_callbacks[entry].publish(_facet_loop(session))
    except BaseException as exc:
        logging.getLogger(__name__).error("Native tool registration failed (%s)",
                                          str(exc) if isinstance(exc, NativeFacetVersionError) else type(exc).__name__)
        if _join_facet(key, session):
            logging.getLogger(__name__).error("Native tool rollback failed")
        if not isinstance(exc, (Exception, asyncio.CancelledError)):
            raise
        return 1
    with _LOCK:
        _SESSIONS[key] = session
        _ROOT_CLAIMS.remove(key)
    return 0


def _detachable_tool(tool: _RegisteredTool) -> bool:
    desc = tool.descriptor
    return not (desc.inspect_registry or desc.resident_mutation or desc.resident_recall or desc.resident_management)


def _bindings(session: _RootToolSession) -> _ToolBindings:
    # Observe the complete candidate, independent of provider mount order.
    # Only callbacks from this table can enter its resulting invocation scopes.
    scopes = {}
    for entry, observer in session.observers.items():
        scope = observer.bind({producer.split(".")[2]: value for producer, value in session.publications.items()
                               if value.topic == observer.topic})
        if not callable(scope):
            raise ValueError("invalid service observer binding")
        scopes.update(dict.fromkeys(session.aliases[entry], scope))
    # A callback may enqueue work on its supplier. Run it first so the
    # supplier observes the write before computing the next one-shot wake.
    order: TopologicalSorter[str] = TopologicalSorter()
    ports = {key.name: (entry, key, port) for entry, (key, port) in session.deadline_ports.items()}
    callbacks = {}
    for entry, task in session.deadlines.items():
        supplier = ports.get(task.requires.name)
        if supplier is None:
            continue
        producer, key, port = supplier
        if key != task.requires:
            raise ValueError("incompatible service deadline port")
        order.add(producer, entry)
        callbacks[entry] = (task, port)
        scopes.update(dict.fromkeys(session.aliases[entry], task.scope))
    bound = tuple(callbacks[name] for name in order.static_order() if name in callbacks)
    return _ToolBindings(session.generation, session.tools, session.search_records, session.aliases,
                         session.expose_discovery_builtins, tuple(sorted(
                             entry.split(".")[2] for entry in session.detachable if entry in session.reload_scopes
                         )), tuple(row for rows in session.dormant.values() for row in rows), session.artifacts, session.events, session.reader, session.controls,
                         session.probes, session.managers, session.projections, session.publications, session.observers, scopes,
                         session.deadlines, session.deadline_ports, bound, session.guides)


def _refusal(reason: str) -> str:
    return json.dumps({"ok": False, "error": reason})


def describe_tool_facet(root: str) -> str:
    try:
        key = _canonical_root(root)
        with _LOCK:
            owner = _SESSIONS.get(key)
            initial = owner.bindings.get(1) if owner else None
        if not initial or not owner:
            return _refusal("initial tool facet not open for root")
        return _describe(initial, extension=bool(owner.base_execution), turn_destinations=owner.tool_observations is not None or owner.consent_enabled or any(service.turn_destinations for service in owner.service_providers.values()))
    except Exception as error:
        logging.getLogger(__name__).error("Native tool facet describe failed (%s)", type(error).__name__)
        return _refusal("tool facet describe failed")


def success_hint_declarations(source: FacetToolDescriptor) -> list[dict[str, str]]:
    if not source.next_tool_hints:
        return []
    from pal.execution.tool_facade import NextToolHint
    from pal.shared.diagnostics import diagnostic_text

    hints = []
    seen = set()
    for name, when in source.next_tool_hints:
        hint = NextToolHint(name=name, use_when=when)
        if name == source.alias or name in seen:
            raise ValueError(f"invalid next-tool relation for {source.alias}")
        seen.add(name)
        # Cross-plugin peers may not be mounted in this independent sidecar.
        # Execution resolves these links against the final role generation.
        hints.append({"name": name, "use_when": diagnostic_text(hint.use_when.strip())})
    return hints


def _describe(session: _ToolBindings, *, extension: bool = False, turn_destinations: bool = False) -> str:
    tools_list = []
    for alias in sorted(session.tools):
        desc = session.tools[alias].descriptor
        tools_list.append({
            "is_parallel_safe": desc.is_parallel_safe, "lifecycle_access": desc.lifecycle_access,
            "alias": desc.alias,
            "canonical": desc.canonical,
            "mode": desc.mode,
            "domain": desc.domain,
            "namespace": desc.namespace,
            "family": desc.family,
            "module_id": desc.module_id,
            "summary": desc.summary or desc.description,
            "description": desc.description,
            "tags": list(desc.tags),
            "input_schema": desc.input_schema,
            "inspect_registry": desc.inspect_registry,
            "requires_approval": desc.requires_approval,
            "consent": desc.consent,
            "resident_recall": desc.resident_recall,
            "resident_mutation": desc.resident_mutation,
            "resident_management": desc.resident_management,
        })
        if record := session.search_records.get(alias):
            tools_list[-1]["search_contract"] = {
                key: record[key] for key in (
                    "input_contract", "use_when", "do_not_use_when", "execution", "tags",
                ) if key in record
            }
        if desc.context_purpose != "tool_output":
            tools_list[-1]["context_purpose"] = desc.context_purpose
        if desc.echo_tag:
            tools_list[-1]["echo_tag"] = desc.echo_tag
        if hints := success_hint_declarations(desc):
            tools_list[-1]["next_tool_hints"] = hints
        if desc.output_schema is not None:
            tools_list[-1]["output_schema"] = desc.output_schema
        if desc.mode == "direct" and desc.provider_schema is not None:
            tools_list[-1]["provider_schema"] = desc.provider_schema
        transform = session.tools[alias].transform
        if transform is not None:
            tools_list[-1]["isolated_transform"] = {
                "output_tokens": transform.output_tokens, "temperature": transform.temperature,
            }
    described: dict[str, Any] = {
        "ok": True,
        "generation": session.generation,
        "manager_pids": {entry.split(".")[2]: pid for entry, pid in session.managers.items()},
        "idle_probes": {entry.split(".")[2]: sorted(session.aliases[entry]) for entry in session.probes
                        if len(entry.split(".")) == 4 and entry.split(".")[2] in session.manageable},
        "expose_discovery_builtins": session.expose_discovery_builtins or any(
            t["mode"] == "indirect" for t in tools_list
        ),
        "tools": tools_list,
        "developer_guides": [
            {"section": guide.section, "title": guide.title, "priority": guide.priority, "text": guide.text}
            for entry in sorted(session.guides) for guide in session.guides[entry]
        ],
        "manageable": session.manageable,
        "dormant": session.dormant,
    }
    if extension:
        host = files("pal.execution").joinpath("native_direct.json").read_bytes()
        offered = files("pal_shell_native").joinpath("native_direct.json").read_bytes() if _OVERRIDE in session.aliases else b""
        described["binding_groups"] = [{"id": "remote", "host": host.decode(), "offered": offered.decode()}]
    if turn_destinations:
        described["turn_destinations"] = True
    if session.bound_deadlines or any(table.review_wake is not None for table in session.controls.values()):
        described["service_deadline"] = True
        described["deadline_writes"] = sorted(
            alias for task, _ in session.bound_deadlines for alias in task.writes
        )
    if session.controls:
        described["controls"] = [table.describe(entry.split(".")[2]) for entry, table in session.controls.items()]
    if session.search_records:
        # Same (generation, policy, records) tuple the native rank binding
        # receives from the legacy runtime, as JSON arrays.
        domains = search_domain_catalog(session.search_records)
        described["domain_aliases"] = {
            **{key: owner for key, owner in DOMAIN_ALIASES.items() if key != owner and owner in domains},
            **{key: owner for owner, row in domains.items() for key in row["aliases"]},
        }
        described["search_rank"] = build_rank_manifest(session.generation, session.search_records)
    return json.dumps(described)


_DiscoveredService = tuple[str, tuple[str, ...], bool]


def _bind_discovered_service(staged: _RootToolSession, entry: str, discovered: _DiscoveredService) -> None:
    """Validate a late declaration against both local configuration and the installed distribution."""
    version, dependencies, controls = discovered
    parts = entry.split(".")
    if (len(parts) != 4 or parts[:2] != ["pal", "plugins_builtin"] or parts[3] != "native_tools"
            or not parts[2].isascii() or not parts[2].isidentifier() or parts[2] in {"bunshin", "dreaming"}
            or type(version) is not str or not version or type(controls) is not bool or type(dependencies) is not tuple
            or any(type(dep) is not str or not dep.isidentifier() or not dep.isascii() for dep in dependencies)):
        raise ValueError("invalid discovered service declaration")
    path = staged.root / "config/native_tool_providers.json"
    if not stat.S_ISREG(path.lstat().st_mode):
        raise ValueError("provider declarations unavailable")
    modules = json.loads(path.read_text(encoding="utf-8"))["modules"]
    if not isinstance(modules, list) or any(type(name) is not str or not name.strip() for name in modules):
        raise ValueError("invalid configured service list")
    configured = {name.strip() for name in modules}
    if len(configured) != len(modules) or entry not in configured:
        raise ValueError("service is not explicitly configured")
    # Only the candidate needs new registration metadata. Previously joined
    # dependencies are verified from the immutable base table.
    staged.installed_candidates = ((parts[2], version, dependencies, controls),)
    staged.control_providers = staged.control_providers.copy()
    staged.reload_scopes = staged.reload_scopes.copy()
    for dep in dependencies:
        module = f"pal.plugins_builtin.{dep}.native_tools"
        if module not in staged.aliases:
            raise ValueError("discovered dependency has no active binding")
        staged.reload_scopes.setdefault(module, ())
    services = _installed_services(staged, {entry})
    if entry not in staged.reload_scopes or any(service.turn_destinations for service in services.values()):
        raise ValueError("discovered service requires a cold binding")
    staged.service_providers = {**staged.service_providers, **services}


def stage_tool_binding(root: str, request: tuple[int, int, str, bool, bool] | tuple[int, int, str, bool, bool, bool]
                       | tuple[int, int, str, bool, bool, bool, _DiscoveredService]) -> str:
    try:
        return stage_tool_generation(root, *request)
    except Exception as error:
        logging.getLogger(__name__).error("Native tool binding staging failed (%s)", type(error).__name__)
        return _refusal("invalid tool binding request")


def stage_tool_generation(root: str, base: int, generation: int, entry: str, attach: bool, enabling: bool = False,
                          refresh: bool = False, discovered: _DiscoveredService | None = None) -> str:
    """Stage callback bindings only. The resident alone publishes routes.

    Registration, release and root close are serialized by the native owner.
    Invocation may overlap and resolves the immutable table named by its ticket.
    """
    if (type(base) is not int or type(generation) is not int or not 0 < base < generation < 2**64
            or type(entry) is not str or type(attach) is not bool or type(enabling) is not bool or (enabling and not attach)
            or type(refresh) is not bool or (refresh and (not attach or enabling))):
        return _refusal("invalid tool binding request")
    try:
        key = _canonical_root(root)
    except Exception as error:
        logging.getLogger(__name__).error("Native registration root invalid (%s)", type(error).__name__)
        return _refusal("invalid tool binding request")
    with _LOCK:
        owner = _SESSIONS.get(key)
        if owner is None or generation <= owner.issued:
            return _refusal("invalid tool provider or generation")
        previous = owner.bindings.get(base)
        if discovered is None:
            if entry not in owner.detachable:
                return _refusal("invalid tool provider or generation")
        elif (entry in owner.detachable or entry in owner.original_direct or previous is None
              or "pal.plugins.native_tools" not in previous.aliases):
            return _refusal("invalid discovered provider")
        if refresh and (previous is None or entry not in previous.projections):
            return _refusal("tool service cannot refresh")
        if previous is None or (not refresh and (entry in previous.aliases) == attach):
            return _refusal("stale tool binding")
        if attach and not refresh and (entry in owner.pending_cleanup or any(entry in table.aliases for table in owner.bindings.values())):
            return _refusal("tool provider retirement pending")
        owner.issued = generation
    staged = _RootToolSession(
        root=owner.root, generation=generation, tools=dict(previous.tools), artifacts=previous.artifacts,
        events=previous.events, reader=previous.reader, scope=owner.scope, owned_provider=owner.owned_provider,
        deadlines=dict(previous.deadlines), deadline_ports=dict(previous.deadline_ports),
        guides=dict(previous.guides), publications=dict(previous.publications), observers=dict(previous.observers),
        base_execution=owner.base_execution, base_records=owner.base_records, extension_candidates=owner.extension_candidates,
        probes=dict(previous.probes), managers=dict(previous.managers),
        aliases=dict(previous.aliases), projections=dict(previous.projections), controls=dict(previous.controls), search_records=dict(previous.search_records),
        expose_discovery_builtins=previous.expose_discovery_builtins,
        service_providers=owner.service_providers, detachable=owner.detachable, reload_scopes=owner.reload_scopes,
        control_providers=owner.control_providers, observation_entries=owner.observation_entries,
    )
    try:
        if attach:
            if discovered is not None:
                _bind_discovered_service(staged, entry, discovered)
            if refresh:
                staged.publications.pop(entry, None)
                projection = previous.projections[entry]
                retained = previous.aliases[entry] - projection.aliases
                for alias in projection.aliases:
                    staged.tools.pop(alias)
                    staged.search_records.pop(alias, None)
                _mount_provider(staged, entry, projection.refresh, refreshing=True)
                staged.aliases[entry] |= retained
            elif entry == _OVERRIDE and owner.base_execution:
                _mount_override(staged)
            elif entry in staged.observation_entries:
                _mount_observer(staged, entry)
            else:
                with registration_imports(entry, staged.reload_scopes.get(entry, ())):
                    mod = _load_provider(entry)
                    if entry == owner.owned_provider:
                        register = mod.register_owned_native_tools
                    elif entry in staged.service_providers:
                        register = mod.register_service_native_tools
                    else:
                        register = mod.register_native_tools
                    if enabling and (entry == owner.owned_provider or entry in staged.service_providers):
                        register = partial(register, enabling=True)
                    _mount_provider(staged, entry, register)
            aliases = staged.aliases[entry]
            direct = frozenset(alias for alias in aliases if staged.tools[alias].descriptor.mode == "direct")
            if (not _has_contribution(staged, entry) or direct != (frozenset() if discovered is not None else owner.original_direct[entry])
                    or any(not _detachable_tool(staged.tools[a]) for a in aliases)):
                raise ValueError("service registration changed scope")
            if entry == owner.owned_provider and staged.events is None:
                raise ValueError("missing event producer")
            if entry == _ARTIFACT_PROVIDER and staged.artifacts is None:
                raise ValueError("missing artifact producer")
        else:
            if entry == owner.owned_provider:
                staged.events = None
                staged.reader = ""
            if entry == _ARTIFACT_PROVIDER:
                staged.artifacts = None
            staged.publications.pop(entry, None)
            staged.guides.pop(entry, None)
            staged.observers.pop(entry, None)
            staged.deadlines.pop(entry, None)
            staged.deadline_ports.pop(entry, None)
            staged.probes.pop(entry, None)
            staged.managers.pop(entry, None)
            staged.projections.pop(entry, None)
            staged.controls.pop(entry, None)
            for alias in staged.aliases.pop(entry):
                staged.tools.pop(alias)
                staged.search_records.pop(alias, None)
            if entry == _OVERRIDE and owner.base_execution:
                staged.tools.update(owner.base_execution)
                staged.search_records.update(owner.base_records)
                staged.aliases[_BASE] |= frozenset(owner.base_execution)
        if staged.artifacts is not previous.artifacts or (
            attach and any(staged.tools[a].artifact_consumer for a in staged.aliases[entry])
        ):
            _bind_artifact_consumers(staged)
        if staged.consent_enabled and not owner.consent_enabled:
            raise ValueError("adding human consent requires a cold route binding")
        table = _bindings(staged)
        description = _describe(table, extension=entry == _OVERRIDE and bool(owner.base_execution))
        with _LOCK:
            if (_SESSIONS.get(key) is not owner or owner.bindings.get(base) is not previous
                    or generation in owner.bindings):
                raise ValueError("registration owner changed")
            owner.close_callbacks.update(staged.close_callbacks)
            owner.bindings[generation] = table
            if attach and entry in staged.observation_entries:
                owner.observation_commits[generation] = (base, entry)
        return description
    except Exception as error:
        logging.getLogger(__name__).error("Native registration staging failed (%s)",
                                          str(error) if isinstance(error, NativeFacetVersionError) else type(error).__name__)
        closer = staged.close_callbacks.get(entry)
        detail = str(error) if isinstance(error, NativeFacetVersionError) else "tool provider registration failed"
        if closer:
            with _LOCK:
                owner.pending_cleanup[entry] = closer
                owner.failed_stages[generation] = entry
            return json.dumps({"ok": False, "error": detail, "rollback": True})
        return _refusal(detail)


def start_probe_tool_idle(root: str, generation: int, entry: str, complete: Callable[[int], bool]) -> int:
    """Only a positive idle proof on the owning loop can authorize retirement.

    The native caller holds the admission fence through publication. The
    provider cannot override pending delivery custody or consent.
    """
    try:
        if type(generation) is not int or type(entry) is not str:
            return 1
        with _LOCK:
            owner = _SESSIONS.get(_canonical_root(root))
            table = owner.bindings.get(generation) if owner else None
            probe = table.probes.get(entry) if table else None
        if owner is None or table is None or probe is None:
            return 1

        async def check() -> None:
            code = 2
            try:
                with _LOCK:
                    current = owner.bindings.get(generation) is table
                    unsettled = bool(owner.deliveries or owner.approvals)
                if current:
                    idle = False if unsettled else probe()
                    if type(idle) is bool:
                        code = 0 if idle else 1
            except Exception as error:
                logging.getLogger(__name__).error("Provider idle check failed (%s)", type(error).__name__)
            if not complete(code):
                logging.getLogger(__name__).error("Provider idle receipt rejected")

        return _submit(owner, check)
    except Exception as error:
        logging.getLogger(__name__).error("Provider idle probe unavailable (%s)", type(error).__name__)
        return 1


def start_release_tool_generation(root: str, generation: int, complete: Callable[[int], bool]) -> int:
    """Detach the table first. Keep each retiring registration fenced until cleanup finishes."""
    try:
        if type(generation) is not int:
            return 1
        key = _canonical_root(root)
        with _LOCK:
            owner = _SESSIONS.get(key)
            if owner is None:
                return 1
            failed = owner.failed_stages.pop(generation, None)
            if failed is not None:
                closing = [(failed, owner.pending_cleanup[failed])]
            else:
                if generation not in owner.bindings or len(owner.bindings) < 2:
                    return 1
                retired = owner.bindings.pop(generation)
                for (gen, _, _), pending in owner.approvals.items():
                    if gen == generation:
                        pending.close()
                closing = [
                    (entry, owner.close_callbacks.pop(entry))
                    for entry in reversed(retired.aliases)
                    if entry in owner.close_callbacks and not any(entry in table.aliases for table in owner.bindings.values())
                ]
                owner.pending_cleanup.update(closing)
                if generation == 1:
                    owner.tools = {}
                    owner.aliases = {}
                    owner.search_records = {}

            # Retirement of the base confirms publication. Retirement of the
            # candidate itself is rollback and must never wake its subscribers.
            owner.observation_commits.pop(generation, None)
            publish = []
            for candidate, (base, entry) in tuple(owner.observation_commits.items()):
                if base == generation:
                    publish.append(owner.close_callbacks[entry])
                    del owner.observation_commits[candidate]

        async def release() -> None:
            code = 0
            for observer in publish:
                try:
                    observer.publish(asyncio.get_running_loop())
                except Exception as error:
                    logging.getLogger(__name__).error("Observer publication failed (%s)", type(error).__name__)
                    code = 1
            for entry, closer in closing:
                try:
                    await _resolved(closer())
                except (Exception, asyncio.CancelledError) as error:
                    logging.getLogger(__name__).error("Native registration cleanup failed (%s)", type(error).__name__)
                    code = 1
                else:
                    with _LOCK:
                        del owner.pending_cleanup[entry]
            try:
                if not complete(code):
                    logging.getLogger(__name__).error("Generation retirement completion rejected")
            except Exception as error:
                logging.getLogger(__name__).error("Generation retirement completion failed (%s)", type(error).__name__)

        return _submit(owner, release)
    except Exception as error:
        logging.getLogger(__name__).error("Generation retirement start failed (%s)", type(error).__name__)
        return 1


def _submit(session: _RootToolSession, run: Callable[[], Coroutine[Any, Any, None]]) -> int:
    loop = _facet_loop(session)
    # Only the facet loop owns these tasks. The native completion port
    # already owns the return path, so no concurrent Future is needed.
    def finished(task: asyncio.Task[None]) -> None:
        session.tasks.discard(task)
        if task.cancelled():
            logging.getLogger(__name__).error("Facet delivery cancelled")
        elif (error := task.exception()) is not None:
            logging.getLogger(__name__).error("Facet delivery failed (%s)", type(error).__name__)

    def start() -> None:
        task = loop.create_task(run())
        session.tasks.add(task)
        task.add_done_callback(finished)

    try:
        loop.call_soon_threadsafe(start)
    except RuntimeError:
        return 1
    return 0


def start_service_deadline(root: str, generation: int, routes: FacetDestinations,
                           complete: Callable[[int], bool]) -> int:
    try:
        key = _canonical_root(root)
        with _LOCK:
            session = _SESSIONS.get(key)
            table = session.bindings.get(generation) if session is not None else None
        if session is None or table is None:
            return 1

        async def deliver() -> None:
            result = await _deadline(table, routes)
            try:
                if not complete(result):
                    logging.getLogger(__name__).error("Native deadline completion rejected")
            except Exception as error:
                logging.getLogger(__name__).error("Native deadline completion failed (%s)", type(error).__name__)

        return _submit(session, deliver)
    except Exception as error:
        logging.getLogger(__name__).error("Native deadline start failed (%s)", type(error).__name__)
        return 1


async def _deadline(table: _ToolBindings, routes: FacetDestinations) -> int:
    earliest = 0
    for task, port in table.bound_deadlines:
        try:
            delay = await task.invoke(port, routes)
            if type(delay) is not int or not 0 <= delay < 2**31:
                raise ValueError("invalid service deadline")
        except (Exception, asyncio.CancelledError) as error:
            logging.getLogger(__name__).error("Service deadline failed (%s)", type(error).__name__)
            return -1
        if delay and (not earliest or delay < earliest):
            earliest = delay
    return earliest


def start_control_generation(root: str, generation: int, wire: str,
                             complete: Callable[[str], bool]) -> int:
    try:
        key = _canonical_root(root)
        with _LOCK:
            session = _SESSIONS.get(key)
            table = session.bindings.get(generation) if session is not None else None
        if session is None or table is None:
            return 1

        async def deliver() -> None:
            result = await _control(table, wire)
            try:
                if not complete(result):
                    logging.getLogger(__name__).error("Native control completion rejected")
            except Exception as error:
                logging.getLogger(__name__).error("Native control completion failed (%s)", type(error).__name__)

        return _submit(session, deliver)
    except Exception as error:
        logging.getLogger(__name__).error("Native control start failed (%s)", type(error).__name__)
        return 1


async def _control(table: _ToolBindings, wire: str) -> str:
    """Invoke a single owner-selected callback. Never resolve a command by name."""
    try:
        request = json.loads(wire)
        callbacks = table.controls["pal.plugins_builtin." + request["owner"] + ".native_tools"]
        slot = request["slot"]
        if callbacks.generation != request["binding"] or type(slot) is not int or slot < 1:
            raise ValueError("invalid control callback binding")
        if request["operation"] == "review_tool":
            return callbacks.prepare_review(slot, request["arguments"])
        if request["operation"] == "review_due":
            return callbacks.review_due(slot)
        if request["operation"] == "interaction":
            return callbacks.interact(slot, request)
        if request["operation"] == "parse":
            return callbacks.parse(slot, request)
        if request["operation"] == "execute":
            return str(await callbacks.execute(
                slot, request["action"], request.get("captures"), request.get("text_loan"),
                reservation=request.get("reservation"), review_profile=request.get("review_profile"),
                review_failure=request.get("review_failure")))
        raise ValueError("invalid control callback operation")
    except (Exception, asyncio.CancelledError) as error:
        logging.getLogger(__name__).error("Plugin control callback failed (%s)", type(error).__name__)
        return ""


def _consent_refusal(tool: _RegisteredTool, decision: native_approval.Decision) -> ToolFacetReply:
    return ("approval_" + decision.value, tool.descriptor.provider_id, "")


_Decide = Callable[[bool, str, bool], str | None]


def start_tool_invocation_v2(root: str, generation: int, admitted: tuple[ToolFacetRequest, _Decide],
                                   complete: Callable[[ToolFacetReply], bool]) -> int:
    """The resident supplies an immutable authorization rule for this exact generation."""
    try:
        request, decide = admitted
        if not callable(decide):
            return 1
        key = _canonical_root(root)
        with _LOCK:
            session = _SESSIONS.get(key)
            if session is None or type(generation) is not int or generation not in session.bindings:
                return 1
            table = session.bindings[generation]

        async def deliver() -> None:
            try:
                reply = await _invoke(session, table, generation, request, decide)
            except (Exception, asyncio.CancelledError) as exc:
                reply = (False, False, "error", "", "", "python.tool_facet",
                         f"invocation failed ({type(exc).__name__})", False, False, None, None, None, (), None)
            try:
                accepted = complete(reply)
            except Exception as error:
                logging.getLogger(__name__).error("Native tool completion failed (%s)", type(error).__name__)
                accepted = False
            if not accepted:
                logging.getLogger(__name__).error("Native tool completion rejected")
                if len(reply) > 11 and reply[11]:
                    with _LOCK:
                        delivery = session.deliveries.pop(reply[11], None)
                    if delivery is not None and delivery.abort is not None:
                        try:
                            await _resolved(delivery.abort())
                        except (Exception, asyncio.CancelledError) as error:
                            logging.getLogger(__name__).error("Rejected delivery abort failed (%s)", type(error).__name__)

        return _submit(session, deliver)
    except Exception as error:
        logging.getLogger(__name__).error("Native tool invocation start failed (%s)", type(error).__name__)
        return 1


async def _resolved(value: Any) -> Any:
    return await value if inspect.isawaitable(value) else value


_AFFORDANCE_TAIL_BYTES = 2048


def _model_affordances(table: _ToolBindings, candidates: tuple[ToolAffordance, ...]) -> list[dict[str, Any]]:
    if not candidates:
        return []
    from jsonschema import Draft202012Validator
    from referencing import Registry

    from pal.execution.result_guidance import MAX_RESULT_AFFORDANCES, action_key, normalize_affordances

    from pal.shared.diagnostics import diagnostic_text, diagnostic_value

    entries: list[dict[str, Any]] = []
    remaining = _AFFORDANCE_TAIL_BYTES
    # Validate only local schemas, against the same published generation that
    # admitted this call. A suggestion is not admission and never runs a tool.
    schemas = Registry()
    for candidate in normalize_affordances(candidates, limit=None):
        key = action_key(candidate)
        target = table.tools.get(key.alias)
        if target is None or key.alias == "call_tool":
            continue
        try:
            arguments = json.loads(key.arguments_json)
            if (diagnostic_value(arguments) != arguments or not Draft202012Validator(
                    target.descriptor.input_schema, registry=schemas).is_valid(arguments)):
                continue
            tool = key.alias
            if target.descriptor.mode == "indirect":
                # Native discovery exposes this wrapper for indirect tools.
                tool, arguments = "call_tool", {"name": key.alias, "args": arguments}
            elif target.descriptor.mode != "direct":
                continue
            entry = {"tool": tool, "arguments": arguments, "reason": diagnostic_text(candidate.reason, limit=None)}
            size = len(json.dumps(entry, ensure_ascii=False, allow_nan=False, separators=(",", ":")).encode("utf-8")) + 1
            if size > remaining:
                continue
            remaining -= size
            entries.append(entry)
        except Exception:
            # Optional guidance cannot turn an otherwise valid result into a failure.
            continue
        if len(entries) >= MAX_RESULT_AFFORDANCES:
            break
    return entries


def _public_fields(table: _ToolBindings, outcome: FacetToolOutcome, alias: str) -> dict[str, Any]:
    if outcome.ok and not outcome.model_metadata and not outcome.affordances and not outcome.meta:
        return {}
    from pal.shared.diagnostics import diagnostic_text, diagnostic_value

    authored = outcome.model_metadata
    if outcome.meta:
        authored = {**authored, "status_text": outcome.meta}
    result: dict[str, Any] = {}
    if not outcome.ok:
        raw_error = (outcome.structured or {}).get("error")
        for key in ("code", "error"):
            value = authored.get(key)
            if not value and isinstance(raw_error, dict):
                value = raw_error.get("code" if key == "code" else "message")
            if isinstance(value, str) and value:
                result[key] = diagnostic_text(value, limit=None)
    for key in ("recovery", "delivery_error", "status_text"):
        value = authored.get(key)
        if isinstance(value, str) and value:
            result[key] = diagnostic_text(value, limit=None)
    returncode = authored.get("returncode")
    if not outcome.ok and type(returncode) is int:
        result["returncode"] = returncode
    # Detail fields are explicitly selected by the producer. Never render
    # arbitrary business output, private exception chains, or owner receipts.
    detail = authored.get("details")
    if isinstance(detail, dict) and detail:
        result["details"] = diagnostic_value(detail)
    actions = _model_affordances(table, outcome.affordances)
    if actions:
        result["affordances"] = actions
    if not outcome.ok and not actions and not result.get("recovery", "").strip():
        from pal.execution.result_guidance import missing_recovery

        # A non-empty list from the handler is insufficient: every action
        # may have been removed by the captured generation or role scope.
        receipt = outcome.receipt
        if receipt is None or receipt.retry is None:
            receipt = FacetReceipt("failed", EffectOutcome.UNKNOWN, RetryDirective.RECONCILE_FIRST)
        result["contract_error"] = "missing_failure_guidance"
        result["recovery"] = missing_recovery(receipt.effect, receipt.retry)
        logging.getLogger(__name__).warning("Tool %s failed without usable recovery guidance", alias)
    return result


def _model_metadata(table: _ToolBindings, outcome: FacetToolOutcome, alias: str) -> str | tuple[str]:
    result = _public_fields(table, outcome, alias)
    return (json.dumps(result, ensure_ascii=False, allow_nan=False, separators=(",", ":")),) if result else ""


async def _invoke(session: _RootToolSession, table: _ToolBindings, generation: int, request: ToolFacetRequest, decide: _Decide) -> ToolFacetReply:
    key = str(session.root)
    turn_id, call_id, alias, canonical, arguments_json, mode, round_index, call_index, batch_size = request[:9]
    extra = request[-1] if len(request) == 10 else None
    resumed = None if isinstance(extra, str) else extra
    registered = table.tools.get(alias)
    if registered is None or registered.descriptor.canonical != canonical:
        return ("unknown_tool", "python.tool_facet", alias)

    try:
        parsed_args = json.loads(arguments_json) if arguments_json else {}
        if not isinstance(parsed_args, dict):
            raise ValueError("arguments must be a JSON object")
    except Exception as exc:
        return ("invalid_arguments", registered.descriptor.provider_id, str(exc))

    context = {
        "runtime_root": str(session.root),
        "turn_id": turn_id,
        "call_id": call_id,
        "alias": alias,
        "canonical": canonical,
        "mode": mode,
        "round_index": round_index,
        "call_index": call_index,
        "batch_size": batch_size,
    }

    if resumed is not None:
        if registered.transform is None or mode != "indirect" or type(resumed) is not tuple or len(resumed) != 2 or type(resumed[0]) is not bool or type(resumed[1]) is not str:
            return (False, False, "error", "", "", "", "invalid tool continuation", False, False, None, None, None, (), None)
        context["transform"] = resumed

    if registered.observations:
        with _LOCK:
            origin = session.active_turns.get(turn_id)
            if origin and session.tool_observations:
                context["offer_observation"] = session.tool_observations.bind(origin)
    if registered.turn_destinations:
        # Only the exact installed aliases may read a detached snapshot for
        # this invocation. Never pass a lookup by caller-selected turn id.
        with _LOCK:
            origin = session.active_turns.get(turn_id)
            if origin is not None:
                context["turn_destinations"] = (origin, tuple(session.task_destinations.get(turn_id, {}).values()))

    policy_passed = False
    if registered.descriptor.requires_approval and registered.approval_policy is not None:
        try:
            policy_passed = registered.approval_policy(deepcopy(registered.descriptor), deepcopy(parsed_args), dict(context)) is True
        except Exception:
            policy_passed = False
    consent = decide(registered.descriptor.requires_approval, registered.descriptor.consent, policy_passed)
    if consent not in ("none", "required", "on_request"):
        return ("policy_denied", registered.descriptor.provider_id, alias)

    # Only the fixed local file provider can admit detached sources. Hints
    # are separate from arguments and never supplied to an approval callback.
    if (isinstance(extra, str) and alias == "read_file" and canonical == "op_file_read"
            and mode == "direct" and registered.descriptor.module_id == "execution"
            and not registered.descriptor.requires_approval and registered.approval_policy is None
            and consent == registered.descriptor.consent and consent in ("none", "on_request")
            and type(parsed_args.get("target", 0)) is int and parsed_args.get("target", 0) == 0):
        context["source_window"] = (json.dumps([generation, turn_id, round_index]), call_index,
                                    json.loads(extra)[:min(3, max(0, batch_size - call_index - 1))])

    approval_key = generation, turn_id, call_id
    invocation = None
    if consent != "none":
        with _LOCK:
            origin = session.active_turns.get(turn_id)

            def current() -> bool:
                with _LOCK:
                    return bool(call_id and origin and _SESSIONS.get(key) is session
                                and session.active_turns.get(turn_id) is origin
                                and session.bindings.get(generation) is table
                                and session.approvals.get(approval_key) is invocation)

            if approval_key in session.approvals:
                return _consent_refusal(registered, native_approval.Decision.CANCELLED)
            invocation = native_approval.Invocation(
                key, origin, session.presenters.get(turn_id), current,
                (generation, turn_id, call_id, alias, canonical, mode, arguments_json),
            )
            session.approvals[approval_key] = invocation
    try:
        if invocation is not None:
            if consent == "required":
                prompt = native_approval.Prompt(
                    f"Allow {alias} once?\n{json.dumps(parsed_args, ensure_ascii=True, sort_keys=True)}",
                )
                decision = await invocation.request(prompt)
                if decision is not native_approval.Decision.APPROVED:
                    return _consent_refusal(registered, decision)
            else:
                context["request_approval"] = invocation.request
        scope = table.scopes.get(alias)
        if scope is None:
            outcome = await _resolved(registered.handler(parsed_args, context))
        else:
            with scope():
                outcome = await _resolved(registered.handler(parsed_args, context))
    except Exception as exc:
        from pal.shared.diagnostics import diagnostic_text, exception_report

        logging.getLogger(__name__).warning("%s", exception_report(exc))
        return ("handler_error", registered.descriptor.provider_id, diagnostic_text(str(exc) or type(exc).__name__, limit=None))

    finally:
        if invocation is not None:
            with _LOCK:
                invocation.close()
                session.approvals.pop(approval_key, None)

    # Validate the complete Portal reply before publishing a delivery token.
    # A failed conversion must leave no reservation for a future turn to find.
    if not isinstance(outcome, FacetToolOutcome):
        return ("invalid_tool_outcome", registered.descriptor.provider_id, "")
    delivery = outcome.delivery
    diagnostic = "tool facet reply encoding failed"
    try:
        if outcome.transform is not None:
            if (registered.transform is None or resumed is not None or mode != "indirect" or delivery is not None
                    or outcome.receipt or outcome.contexts or outcome.captures or outcome.ok
                    or outcome.affordances or outcome.model_metadata or outcome.meta
                    or type(outcome.transform) is not tuple or len(outcome.transform) != 2
                    or not all(type(text) is str and text for text in outcome.transform)):
                raise ValueError("invalid tool transformation request")
            return outcome.transform
        structured_json = json.dumps(outcome.structured, allow_nan=False, ensure_ascii=False) if outcome.structured is not None else ""
        encoded: list[FacetContextWire] = []
        for body in outcome.contexts:
            if registered.background_reader and outcome.ok and "background_workflow_id" in body.metadata:
                metadata_map = dict(body.metadata)
                workflow_id = metadata_map.pop("background_workflow_id")
                if not isinstance(workflow_id, str) or not workflow_id or "\0" in workflow_id or body.semantic_kind != "runtime_context":
                    raise ValueError("invalid background result identity")
                workflow_id.encode("utf-8")
                encoded.append((*replace(body, metadata=metadata_map).as_tuple(), workflow_id))
            else:
                encoded.append(body.as_tuple())
        contexts = tuple(encoded)
        status = outcome.status or ("ok" if outcome.ok else "error")
        provider_id = outcome.provider_id or registered.descriptor.provider_id
        if not outcome.ok and outcome.receipt is None and outcome.transform is None:
            outcome = replace(outcome, receipt=FacetReceipt("failed", EffectOutcome.UNKNOWN, RetryDirective.RECONCILE_FIRST))
        model_metadata = _model_metadata(table, outcome, alias) if outcome.transform is None else ""
        for field_value in (status, outcome.content, structured_json, provider_id, *model_metadata):
            field_value.encode("utf-8")
        for optional in (outcome.stagnation_structured_json, outcome.stagnation_text):
            if optional is not None:
                optional.encode("utf-8")
        for wire in contexts:
            content, semantic_kind, metadata, artifacts = wire[:4]
            for text in (content, semantic_kind, metadata, *artifacts):
                text.encode("utf-8")
        receipt = outcome.receipt.as_tuple(outcome.ok) if outcome.receipt is not None else None
        token = f"deliv-{uuid.uuid4().hex}" if delivery is not None else None
        base: _BaseReply = (
            True, bool(outcome.ok), status, outcome.content, structured_json, provider_id, model_metadata,
            bool(outcome.stop_after_batch), bool(outcome.finalization_required),
            outcome.stagnation_structured_json, outcome.stagnation_text, token, contexts, receipt,
        )
        reply: ToolFacetReply = base
        if outcome.refresh_projection:
            if (not receipt or token or outcome.captures or outcome.refresh_projection is not True):
                raise ValueError("invalid projection refresh receipt")
            # Derive the owner from the pinned registration, never from tool output.
            owner = next((entry for entry in table.projections if alias in table.aliases[entry]), None)
            if owner is None:
                raise ValueError("unregistered projection refresh")
            reply = (*base, owner.split(".")[2])
        if outcome.captures:
            if not registered.publishes_captures or not token or not receipt or len(outcome.captures) > 64:
                raise ValueError("invalid snapshot publisher")
            captures = []
            for ref in outcome.captures:
                if (ref.origin_call_id != call_id or ref.path != str(session.root / "data/result-snapshots" / (ref.snapshot_id + ".txt"))
                        or len(ref.snapshot_id) != 32 or len(ref.digest) != 64
                        or any(c not in "0123456789abcdef" for c in ref.snapshot_id + ref.digest)
                        or type(ref.size_bytes) is not int or not 0 <= ref.size_bytes < 2**63
                        or len(ref.coverage.encode("utf-8")) > 4096):
                    raise ValueError("invalid capture identity")
                captures.append((ref.snapshot_id, ref.digest, ref.size_bytes, ref.coverage))
            reply = (*base, tuple(captures))
        if token is None or delivery is None:
            return reply
        with _LOCK:
            if _SESSIONS.get(key) is session:
                session.deliveries[token] = delivery
                return reply
        diagnostic = "tool facet retired before delivery"
    except Exception as exc:
        diagnostic += f" ({type(exc).__name__})"
    if delivery is not None and delivery.abort is not None:
        try:
            await _resolved(delivery.abort())
        except Exception:
            diagnostic += "; unpublished delivery abort failed"
    return (False, False, "error", "", "", "python.tool_facet", diagnostic, False, False, None, None, None, (), None)


def lifecycle_tool_facet(
    root: str, kind: int, turn_id: str, endpoint: str = "", channel: str = "",
    reply_target: str = "", control_scope: str = "",
    destinations: tuple[tuple[str, str, str, str], ...] = (),
) -> int:
    try:
        key = _canonical_root(root)
        with _LOCK:
            session = _SESSIONS.get(key)
            if session is None:
                return 1
            route = (endpoint, channel, reply_target, control_scope)
            if any(route) and (kind != 1 or not session.delivery_reader or not all(route)):
                return 1
            if type(destinations) is not tuple or (destinations and (kind != 1 or not endpoint or not session.delivery_reader)):
                return 1
            if kind == 1:
                if not turn_id or turn_id in session.active_turns:
                    return 1
                defaults = {}
                # A service may use a noninteractive endpoint for a scheduled
                # output. A workflow control reader still needs a nonempty scope.
                passive = any(service.turn_destinations for service in session.service_providers.values())
                for row in destinations:
                    if (type(row) is not tuple or len(row) != 4 or any(type(s) is not str or "\x00" in s for s in row)
                            or not all(row[:3]) or row[0] in defaults
                            or (not row[3] and not passive and not session.consent_enabled)):
                        return 1
                    # The native manifest supplies passive destinations too. Keep
                    # them out of control readers when only consent needs the origin.
                    if row[3] or passive:
                        defaults[row[0]] = row
                if defaults:
                    session.task_destinations[turn_id] = defaults
                session.active_turns[turn_id] = route if endpoint and session.delivery_reader else None
                if session.consent_enabled:
                    session.presenters[turn_id] = native_approval.pin(key, session.active_turns[turn_id])
            elif kind in (3, 4):
                session.presenters.pop(turn_id, None)
                for (_, pending_turn, _), pending in session.approvals.items():
                    if pending_turn == turn_id:
                        pending.close()
                session.active_turns.pop(turn_id, None)
                session.task_destinations.pop(turn_id, None)
            elif kind != 2:
                return 1
            session.lifecycle_events.append((kind, turn_id))
        return 0
    except Exception as error:
        logging.getLogger(__name__).error("Native tool lifecycle failed (%s)", type(error).__name__)
        return 1


def channel_artifact_receiver(root: str) -> Callable[[str, str, str, bytes], IncomingArtifact] | None:
    """Resolve only a stable, mounted owner. Physical input precedes BEGIN_TURN."""
    key = _canonical_root(root)

    def current() -> tuple[str, FacetArtifactPort | None]:
        with _LOCK:
            session = _SESSIONS.get(key)
            if not session or session.retiring_key or not session.bindings:
                return "", None
            tables = iter(session.bindings.values())
            port = next(tables).artifacts
            if any(table.artifacts is not port for table in tables):
                return "", None
            return session.scope, port

    scope, port = current()
    if port is None or port.receive is None:
        return None
    receive = partial(port.receive, scope)

    def ingest(channel: str, name: str, mime: str, data: bytes) -> IncomingArtifact:
        if current()[1] is not port:
            raise RuntimeError("artifact owner detached")
        result = receive(channel, name, mime, data)
        if current()[1] is not port:
            if not result.abort():
                logging.getLogger(__name__).warning("Detached channel artifact cleanup pending")
            raise RuntimeError("artifact owner changed")
        return result

    return ingest


from contextvars import ContextVar as _InvocationVariable

# Plugin-local, bound only for an invocation delivered over an authenticated
# attachment. No routing state or writable conversation handle lives here.
private_call_scope: _InvocationVariable[tuple[str, str, str] | None] = _InvocationVariable("private_call_scope", default=None)


def turn_scope(root: str, turn_id: str | None) -> str | None:
    """The scope a tool files a turn's data under, for a turn this facet is running.

    The session's own scope, as the legacy resident answers its execution
    lifetime for a turn it has, and None for a turn it does not have.
    """
    normalized = str(turn_id or "").strip()
    if not normalized:
        return None
    private = private_call_scope.get()
    if private is not None:
        return private[2] if private[:2] == (root, normalized) else None
    with _LOCK:
        session = _SESSIONS.get(_canonical_root(root))
        if session is None or normalized not in session.active_turns:
            return None
        return session.scope


def _facet_loop(session: _RootToolSession) -> asyncio.AbstractEventLoop:
    """Start the session's loop on its thread if it has none, and return it."""
    with _LOCK:
        if session.loop is not None:
            return session.loop
        # A loop can accept call_soon_threadsafe before run_forever starts.
        # Publish one loop and thread together without a blocking ready event.
        loop = asyncio.new_event_loop()

        def run() -> None:
            try:
                loop.run_forever()
            finally:
                try:
                    loop.close()
                finally:
                    with _LOCK:
                        retired = session.retiring_key
                        if retired is not None:
                            _RETIRING_LOOPS.pop(retired, None)
                            _ROOT_CLAIMS.discard(retired)

        thread = threading.Thread(target=run, name=f"facet-loop-{session.scope}", daemon=True)
        try:
            thread.start()
        except BaseException:
            loop.close()
            raise
        session.loop = loop
        session.loop_thread = thread
        return loop


def tool_observation_binding(root: str) -> tuple[int, str]:
    with _LOCK:
        session = _SESSIONS[_canonical_root(root)]
        if not session.base_execution and not any(tool.observations for tool in session.tools.values()):
            return (-1, "")
        if session.tool_observations is None:
            session.tool_observations = ToolObservations()
            session.delivery_reader = True
        port = session.tool_observations
        return (port.reader.fileno(), port.token)


def task_event_binding(root: str, generation: int) -> tuple[int, str]:
    """Resolve once per attachment. Missing bindings fail closed without raising across Portal."""
    try:
        if type(generation) is not int:
            return (-1, "")
        with _LOCK:
            session = _SESSIONS.get(_canonical_root(root))
            table = session.bindings.get(generation) if session is not None else None
            registration = table.events if table is not None else None
            return (registration.port.descriptor, registration.token) if registration else (-1, "")
    except Exception as error:
        logging.getLogger(__name__).error("Task event binding resolution failed (%s)", type(error).__name__)
        return (-1, "")


def _task_events(root: str, token: str) -> FacetTaskEvents | None:
    # The same registration survives unrelated route publications. Never
    # resolve a retired callback against a later attachment at this root.
    with _LOCK:
        owner = _SESSIONS.get(_canonical_root(root))
        if owner is not None and type(token) is str:
            port = owner.tool_observations
            if port is not None and token == port.token:
                return FacetTaskEvents(port.reader.fileno(), port.take, port.settle)
            for table in owner.bindings.values():
                if table.events and table.events.token == token:
                    return table.events.port
    return None


def take_task_event(root: str, token: str) -> int | TaskEventPacket:
    try:
        events = _task_events(root, token)
        return events.take() if events else 3
    except Exception as error:
        logging.getLogger(__name__).error("Task event take failed (%s)", type(error).__name__)
        return 3


def select_task_action(root: str, token: str, selection: TaskSelection) -> int:
    try:
        events = _task_events(root, token)
        return events.select(selection) if events and events.select else 2
    except Exception as error:
        logging.getLogger(__name__).error("Task action selection failed (%s)", type(error).__name__)
        return -1


def settle_task_event(root: str, token: str, claim: str, disposition: int) -> int | TaskEventPacket:
    try:
        events = _task_events(root, token)
        return events.settle(claim, disposition) if events else 3
    except Exception as error:
        logging.getLogger(__name__).error("Task event settle failed (%s)", type(error).__name__)
        return 3


def start_tool_delivery(root: str, token: str, action: int, complete: Callable[[int], bool]) -> int:
    """Transfer one token to its original loop until the physical callback returns."""
    try:
        if type(action) is not int or action not in (1, 2, 3):
            return 1
        key = _canonical_root(root)
        with _LOCK:
            session = _SESSIONS.get(key)
            if session is None or token not in session.deliveries:
                return 1
            handle = session.deliveries.pop(token)

        async def deliver() -> None:
            code = 1
            try:
                if action == 1:
                    code = 0 if handle.commit is None or await _resolved(handle.commit()) else 1
                else:
                    finish = handle.abort if action == 2 else handle.acknowledge
                    if finish is not None:
                        await _resolved(finish())
                    code = 0
            except (Exception, asyncio.CancelledError) as error:
                logging.getLogger(__name__).error("Tool delivery failed (%s)", type(error).__name__)
            if action == 1:
                # The resident must still ACK or abort even when commit refused.
                with _LOCK:
                    session.deliveries[token] = handle
            try:
                if not complete(code):
                    logging.getLogger(__name__).error("Tool delivery completion rejected")
            except Exception as error:
                logging.getLogger(__name__).error("Tool delivery completion failed (%s)", type(error).__name__)

        status = _submit(session, deliver)
        if status:
            with _LOCK:
                session.deliveries[token] = handle
        return status
    except Exception as error:
        logging.getLogger(__name__).error("Tool delivery start failed (%s)", type(error).__name__)
        return 1


def close_tool_facet(root: str) -> int:
    try:
        key = _canonical_root(root)
        retiring: threading.Thread | None = None
        with _LOCK:
            retiring = _RETIRING_LOOPS.get(key)
            if retiring is not None:
                if retiring is threading.current_thread():
                    return 1
            elif key in _ROOT_CLAIMS:
                return 1
            else:
                session = _SESSIONS.get(key)
                if session is None:
                    return 0
                if session.loop_thread is threading.current_thread():
                    # A provider may retire itself before returning a result. Never join
                    # its own loop or stop it before unpublished delivery cleanup runs.
                    task = asyncio.current_task()
                    loop = session.loop
                    if (task is None or loop is None or session.deliveries or session.close_callbacks
                            or session.pending_cleanup or session.approvals or session.tasks.difference({task})):
                        return 1

                    def stopped(_: asyncio.Task[Any]) -> None:
                        loop.stop()

                    session.retiring_key = key
                    _ROOT_CLAIMS.add(key)
                    _RETIRING_LOOPS[key] = session.loop_thread
                    del _SESSIONS[key]
                    task.add_done_callback(stopped)
                    return 0
                _ROOT_CLAIMS.add(key)
                del _SESSIONS[key]
                approvals = tuple(session.approvals.values())
        if retiring is not None:
            retiring.join(timeout=_JOIN_TIMEOUT_SECONDS)
            return 0 if not retiring.is_alive() else 1
        failed = False
        for pending in approvals:
            try:
                pending.close()
            except (Exception, asyncio.CancelledError) as error:
                logging.getLogger(__name__).error("Final approval withdrawal failed (%s)", type(error).__name__)
                failed = True
        return _join_facet(key, session) or int(failed)
    except Exception as error:
        logging.getLogger(__name__).error("Native tool facet close failed (%s)", type(error).__name__)
        return 1


def _join_facet(key: str, session: _RootToolSession) -> int:
    if session.loop is None and not (session.deliveries or session.close_callbacks or session.pending_cleanup):
        _release_root(key)
        return 0

    # An unpublished registration or the final host join has no admitted
    # work. Drain callbacks on the plugin loop before its image can unload.
    loop = _facet_loop(session)
    thread = session.loop_thread
    with _LOCK:
        session.retiring_key = key
    completed = False

    async def retire() -> None:
        nonlocal completed
        ok = True
        try:
            for handle in list(session.deliveries.values()):
                if handle.abort is not None:
                    try:
                        await _resolved(handle.abort())
                    except (Exception, asyncio.CancelledError) as error:
                        logging.getLogger(__name__).error("Final delivery abort failed (%s)", type(error).__name__)
                        ok = False
            session.deliveries.clear()
            if session.tool_observations is not None:
                session.tool_observations.close()
            for closer in reversed([*session.close_callbacks.values(), *session.pending_cleanup.values()]):
                try:
                    await _resolved(closer())
                except (Exception, asyncio.CancelledError) as error:
                    logging.getLogger(__name__).error("Final registration cleanup failed (%s)", type(error).__name__)
                    ok = False
            completed = ok
        finally:
            loop.call_soon(loop.stop)

    if thread is None or _submit(session, retire):
        return 1
    thread.join(timeout=_JOIN_TIMEOUT_SECONDS)
    return 0 if not thread.is_alive() and completed else 1


def mount_callable_tools(
    register: Callable[[FacetToolDescriptor, FacetToolHandler], None],
    specs: list[tuple[FacetToolDescriptor, Callable[..., Any]]],
) -> None:
    """Adapt Pal plugin tool callables into typed Portal facet handlers.

    Preserves each descriptor's canonical identity, schema, mode, and
    requires_approval boundary without importing MainContext or LLMRuntime.
    """
    for descriptor, fn in specs:
        def _wrap(func: Callable[..., Any] = fn, desc: FacetToolDescriptor = descriptor) -> FacetToolHandler:
            def _handler(args: dict[str, Any], ctx: dict[str, Any]) -> FacetToolOutcome | Awaitable[FacetToolOutcome]:
                raw = func(args, ctx)
                if inspect.isawaitable(raw):
                    async def finish() -> FacetToolOutcome:
                        return project(await raw)
                    return finish()
                return project(raw)

            def project(raw: Any) -> FacetToolOutcome:
                if isinstance(raw, FacetToolOutcome):
                    return raw
                if isinstance(raw, dict):
                    ok = bool(raw.get("ok", True))
                    content = raw.get("content")
                    if not isinstance(content, str):
                        content = json.dumps(raw, ensure_ascii=False)
                    return FacetToolOutcome(
                        ok=ok,
                        content=content,
                        structured=raw,
                        provider_id=desc.provider_id,
                    )
                return FacetToolOutcome(ok=True, content=str(raw), provider_id=desc.provider_id)
            return _handler
        register(descriptor, _wrap())
