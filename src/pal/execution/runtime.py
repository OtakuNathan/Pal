from __future__ import annotations

from pal.execution.tool_facade import LifecycleAccess
from typing import cast
from pal.execution.turn_io_contracts import TURN_IO, TurnIOPort

import hashlib

from pal.execution.result_snapshots import (ResultSnapshotStore, ResultSnapshotStorePort, SnapshotStoreFactory,
    render_snapshot_hint, snapshot_hint_variants)

from pal.shared.tool_protocol import ToolCallIR, ToolContextMessageIR
from pal.shared.registration import RegistrationKey, OwnerRelation, OwnershipEvent, owner_relation, reduce_ownership

from pal.shared.tool_protocol import new_tool_call

import asyncio
import contextlib
import inspect
import json
import logging
import threading
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, field, replace
from pathlib import Path
from typing import TYPE_CHECKING, Any

from jsonschema import Draft202012Validator
from jsonschema.exceptions import ValidationError as JsonSchemaValidationError
from pydantic import BaseModel, ValidationError

from pal.execution.capability_compiler import compile_provider_subtree
from pal.execution.contracts import (
    CapabilityCall,
    CapabilityDescriptor,
    CapabilityResult,
    ExecutionRuntimePort,
    ToolCallBudget,
)
from pal.execution.tool_facade import (
    CompleteResult,
    EffectKind,
    EffectOutcome,
    EffectReceipt,
    FailedResult,
    Idempotency,
    InvocationMode,
    McpToolOutput,
    PagingMode,
    RejectedResult,
    RetryDirective,
    RetryPolicy,
    ToolAffordance,
    ToolExecutionError,
    ToolHandlerResult,
    ToolInvocationResult,
    ToolRejectedError,
    dump_input,
    dump_output,
    rejection,
    render_invalid_arguments,
    validate_output,
    validation_error_details,
)
from pal.shared.diagnostics import diagnostic_text, diagnostic_value, diagnostic_summary, exception_report, exception_summary, exception_reason, diagnostic_reason
from pal.execution.tool_presentation import native_input_contract, render_tool_definition, render_tool_search
from pal.shared.result_rendering import render_structured_for_llm
from pal.execution.dispatch import DispatchCode, DispatchFactory, PythonDispatch
from pal.execution.discovery_catalog import CatalogFactory, CatalogQuery, INDEX_FIELDS
from pal.execution.search_rank_contract import RankQuery
from pal.execution.native_worker import run_native_worker
from pal.execution.result_rules import PYTHON_RESULT_RULES, ResultFacts, ResultRoute, ResultRulesPort, ResultSource
from pal.execution.output_rules import (
    MetadataField, OutputCode, OutputRulesPort, PresentationFacts, PresentationKind,
    PreviewKind, PYTHON_OUTPUT_RULES, render_preview,
)
from pal.execution.frozen_surface import FrozenToolSurface, SurfaceConstructor
from pal.execution.tool_registry import (
    CompiledToolRecord,
    tool_read_contract,
    ToolRegistryGeneration,
    compile_registry_generation,
)
from pal.execution.result_guidance import (
    action_key,
    normalize_affordances,
    resolve_failure_guidance,
)
from pal.shared import ToolExecutionResult
from pal.foundation.lifecycle_gate import LifecycleGatePort, WriterPreferredRWGate
from pal.foundation.native_lifecycle_gate import GateCode, GateMode, NativeGateError, NativeLifecycleGate, NativeMountAdmission
from pal.shared.capability_forest import BindingAdmissionPort
from pal.execution.logical_sessions import LogicalExecutionSessions
from pal.execution.session_state import DEFAULT_RESULT_RETENTION_USER_TURNS
from pal.execution.session_state import (
    FileDeliveryManifest,
    InMemoryLogicalExecutionState,
    LogicalExecutionContext,
    LogicalExecutionStateBackend,
)
from pal.shared import (
    BoundCapabilityAction,
    MountedSubtreeHandle,
    RuntimeStatus,
    SINGLETON_TARGET,
)
from pal.execution.discovery_terms import search_facets as _search_facets
from pal.execution.discovery_terms import ACTION_WORDS, PURPOSE_STOP_WORDS, fuzzy_query_matches, normalize_domain, partial_query_match, purpose_action_evidence, purpose_relevance, query_vocabulary, retrieval_candidates, tool_domain, tool_search_terms

if TYPE_CHECKING:
    from pal.core.module_registry import ModuleHandle


# Diagnostic previews are independent of the caller's normal-output budget.
# Complete diagnostics remain in snapshots; status and recovery are outside it.
_DIAGNOSTIC_PREVIEW_CHARS = 1600
_LOGGER = logging.getLogger(__name__)

# A leading structured fact block larger than this is not treated as a
# minimum envelope (it would dwarf the budget it claims to be necessary for).
_MAX_FACT_BLOCK_CHARS = 1_200


def _leading_fact_block(text: str) -> str | None:
    """Return the leading JSON object of a facts-first result body, if any."""

    import json

    stripped = str(text or "").lstrip()
    try:
        value, end = json.JSONDecoder().raw_decode(stripped)
    except ValueError:
        return None
    if not isinstance(value, dict) or end > _MAX_FACT_BLOCK_CHARS:
        return None
    return stripped[:end]


def _invocation_args(
    validated: BaseModel | dict[str, Any],
) -> dict[str, Any]:
    if not isinstance(validated, BaseModel):
        return dict(validated)
    return dump_input(validated)


@dataclass
class ExecutionRuntime(ExecutionRuntimePort):
    transient: bool = field(default=False, init=False)
    activity_decorator: Any | None = field(default=None, kw_only=True)
    provider_registry: dict[str, Any] = field(default_factory=dict)
    runtime_root: Path | None = None
    logical_state: LogicalExecutionStateBackend = field(
        default_factory=InMemoryLogicalExecutionState
    )
    execution_sessions: LogicalExecutionSessions = field(default_factory=LogicalExecutionSessions)
    result_snapshots: ResultSnapshotStorePort | None = None
    snapshot_store_factory: SnapshotStoreFactory = field(default=ResultSnapshotStore, kw_only=True, repr=False)
    lifecycle_controller: Any | None = None
    lifecycle_gate: LifecycleGatePort = field(default_factory=WriterPreferredRWGate)
    sync_executor_max_workers: int = 4
    sync_executor: ThreadPoolExecutor | None = None
    _interrupt_handles: dict[str, set[Any]] = field(default_factory=dict)
    _interrupt_tasks: dict[str, asyncio.Task[None]] = field(default_factory=dict)
    _interrupt_state_lock: threading.Lock = field(default_factory=threading.Lock)
    _registry_lock: threading.RLock = field(default_factory=threading.RLock, init=False, repr=False)
    dispatch_factory: DispatchFactory | None = field(default=None, kw_only=True, repr=False)
    catalog_factory: CatalogFactory | None = field(default=None, kw_only=True, repr=False)
    result_rules: ResultRulesPort = field(default=PYTHON_RESULT_RULES, kw_only=True, repr=False)
    _registry_generation: ToolRegistryGeneration = field(init=False, repr=False)
    _frozen_tool_surface: FrozenToolSurface | None = field(default=None, init=False, repr=False)
    _staged_registry_base: int | None = field(default=None, init=False, repr=False)
    _native_registry_owner: NativeLifecycleGate | None = field(default=None, init=False, repr=False)

    def adopt_host_state(self, previous: ExecutionRuntime) -> None:
        """Transfer framework-owned session state at a fenced implementation swap.

        Plugin-owned fields stay with their implementation. Keep this explicit so
        adding an implementation field cannot silently make it transferable.
        """
        if self.result_snapshots is not previous.result_snapshots:
            if self.result_snapshots.references():
                raise RuntimeError("Cannot adopt host state over a candidate with live output snapshots")
            self.result_snapshots.close()
        self.activity_decorator = previous.activity_decorator
        self.provider_registry = previous.provider_registry
        self.runtime_root = previous.runtime_root
        self.logical_state = previous.logical_state
        self.execution_sessions = previous.execution_sessions
        self.result_snapshots = previous.result_snapshots
        self.snapshot_store_factory = previous.snapshot_store_factory
        self.lifecycle_controller = previous.lifecycle_controller
        self.lifecycle_gate = previous.lifecycle_gate
        self.sync_executor_max_workers = previous.sync_executor_max_workers
        self.sync_executor = previous.sync_executor
        self._interrupt_handles = previous._interrupt_handles
        self._interrupt_tasks = previous._interrupt_tasks
        self._interrupt_state_lock = previous._interrupt_state_lock
        self._registry_lock = previous._registry_lock
        self.dispatch_factory = previous.dispatch_factory
        self.catalog_factory = previous.catalog_factory
        self.result_rules = previous.result_rules
        self._registry_generation = previous.registry_generation
        self._frozen_tool_surface = previous._frozen_tool_surface
        self._staged_registry_base = None
        self._native_registry_owner = previous._native_registry_owner

    def __post_init__(self) -> None:
        gate = self.lifecycle_gate
        if isinstance(gate, NativeLifecycleGate) and gate.registry_enabled:
            self._native_registry_owner = gate
        self.dispatch_factory = self.dispatch_factory or PythonDispatch
        self._registry_generation = ToolRegistryGeneration.empty(dispatch_factory=self.dispatch_factory, result_rules=self.result_rules, catalog_factory=self.catalog_factory)
        self.execution_sessions.state_backend = self.logical_state
        if self.result_snapshots is None:
            self.result_snapshots = self.snapshot_store_factory(self.runtime_root)
        if self.sync_executor is None:
            self.sync_executor = ThreadPoolExecutor(
                max_workers=self.sync_executor_max_workers,
                thread_name_prefix="pal-exec",
            )

    def build_introspection_provider(self):
        from .capabilities import ExecutionIntrospectionProvider
        return ExecutionIntrospectionProvider(runtime=self)

    def build_runtime_state_port(self):
        from .runtime_state import ExecutionRuntimeStatePort
        return ExecutionRuntimeStatePort(self)

    def project_execution_view(self, view):
        return view

    def role_capabilities(self, allowed):
        return allowed

    def project_role_descriptor(self, descriptor):
        return descriptor

    def create_role_session_driver(self):
        return None

    def prepare_prompt_context(self, memory, continuation, *, context_view=None, include_live: bool = True) -> None:
        """Apply request visibility, optionally including owner-produced live updates."""
        if include_live:
            self.prepare_model_context(memory, continuation, context_view=context_view)
        else:
            ExecutionRuntime.prepare_model_context(self, memory, continuation, context_view=context_view)

    def prepare_model_context(self, memory, continuation, *, context_view=None):
        """Record file-result visibility for this request, not the whole lifetime."""
        result_ids = (
            (call_id for turn in context_view.turns.values() for call_id in turn.tool_results)
            if context_view is not None else ()
        )
        self.execution_sessions.set_visible_results(continuation.turn_id, result_ids)

    def model_response_received(self, continuation):
        """Allow an optional execution owner to refresh outside request assembly."""

    async def execute_remote_file_async(self, action: str, call: CapabilityCall) -> CapabilityResult:
        """Execution extensions override this boundary to route worker file calls."""
        raise ToolRejectedError("Remote file access requires the remote execution plugin.",
                                error_code="unsupported_target")

    def observe_tool_delivery(self, call, result):
        """Record coverage proven by a durably committed tool result."""

    async def acknowledge_tool_result_async(self, call_id: str, turn_id: str) -> None:
        """Execution extensions acknowledge owner-produced results after delivery."""

    def stagnation_payload(self, call, result):
        return {"ok": result.ok, "text": result.text, "structured": result.structured}

    async def close_role_work(self):
        pass

    async def complete_evidence(self, call, result, **kwargs):
        return result

    def execution_diagnostics(self):
        return {"backend": "python", "sessions": 0}

    async def shutdown_async(self):
        self.shutdown()

    async def prepare_shutdown_async(self):
        pass

    def shutdown(self) -> None:
        self.result_snapshots.discard_pending()
        with self._interrupt_state_lock:
            handles = {
                handle
                for bucket in self._interrupt_handles.values()
                for handle in bucket
            }
            self._interrupt_handles.clear()
            self._interrupt_tasks.clear()
        for handle in handles:
            terminate = getattr(handle, "terminate", None)
            if callable(terminate):
                with contextlib.suppress(Exception):
                    terminate()
        if self.sync_executor is not None:
            self.sync_executor.shutdown(wait=False, cancel_futures=True)
            self.sync_executor = None

    @property
    def native_registry_owner(self) -> NativeLifecycleGate | None:
        owner = self._native_registry_owner
        if owner is not None and self.lifecycle_gate is not owner:
            raise RuntimeError("native registry and lifecycle gate owners cannot diverge")
        return owner

    @property
    def registry_generation(self) -> ToolRegistryGeneration:
        if self.native_registry_owner is not None:
            # Only protects the immutable Python callback/metadata payload
            # from the native commit-to-receipt window, not liveness.
            with self._registry_lock:
                return self._registry_generation
        return self._registry_generation

    @property
    def frozen_tool_surface(self) -> FrozenToolSurface | None:
        return self._frozen_tool_surface

    def freeze_tool_surface(self, constructor: SurfaceConstructor | None = None) -> None:
        with self._registry_lock:
            if self._frozen_tool_surface is not None:
                raise RuntimeError("model tool surface is already frozen")
            self._frozen_tool_surface = FrozenToolSurface(self._registry_generation, constructor)

    def retire_tool_surface_for_shutdown(self) -> None:
        """Release the lifetime-frozen manifest after resident admission has closed.

        Shutdown must be able to withdraw direct tools and restore execution
        overlays without pretending that those changes are an online update.
        This operation belongs to the terminal host shutdown path only.
        """
        with self._registry_lock:
            self._frozen_tool_surface = None

    @property
    def capability_registry(self):
        return self.registry_generation.capability_registry

    @property
    def capability_forest(self):
        return self.registry_generation.forest

    @property
    def compiled_capability_index(self):
        return self.registry_generation.capability_index

    @property
    def bound_action_index(self):
        return self.registry_generation.canonical_bindings

    @property
    def turn_io(self) -> TurnIOPort | None:
        return cast(TurnIOPort | None, self.provider_registry.get(TURN_IO.name))

    def validate_provider_ref(self, provider_id: str, provider: Any, *, owner_id: str) -> None:
        key = RegistrationKey.parse(provider_id)
        if key.domain != owner_id:
            raise ValueError(f"Provider {provider_id} does not belong to module {owner_id}")
        if provider_id == TURN_IO.name:
            TURN_IO.validate(provider)
        reduce_ownership(owner_relation(self.provider_registry.get(provider_id), provider), OwnershipEvent.CLAIM)

    def register_provider_ref(self, provider_id: str, provider: Any, *, owner_id: str) -> None:
        with self._registry_lock:
            self.validate_provider_ref(provider_id, provider, owner_id=owner_id)
            self.provider_registry[provider_id] = provider

    def replace_provider_ref(self, provider_id: str, provider: Any, *, owner_id: str, expected: object) -> None:
        with self._registry_lock:
            if self.provider_registry.get(provider_id) is not expected:
                raise ValueError(f"Provider replacement source changed: {provider_id}")
            key = RegistrationKey.parse(provider_id)
            if key.domain != owner_id:
                raise ValueError(f"Provider {provider_id} does not belong to module {owner_id}")
            if provider_id == TURN_IO.name:
                TURN_IO.validate(provider)
            self.provider_registry[provider_id] = provider

    def unregister_provider_ref(self, provider_id: str, *, expected: object) -> None:
        with self._registry_lock:
            relation = owner_relation(self.provider_registry.get(provider_id), expected)
            target = reduce_ownership(relation, OwnershipEvent.RELEASE)
            if relation is OwnerRelation.SELF and target is OwnerRelation.VACANT:
                self.provider_registry.pop(provider_id)

    def begin_tool_result_turn(
        self,
        *,
        turn_id: str,
        scope_key: str = "",
        retention_user_turns: int = DEFAULT_RESULT_RETENTION_USER_TURNS,
        input_id: str = "",
    ) -> LogicalExecutionContext:
        return self.execution_sessions.begin_turn(
            runtime_root=self.runtime_root,
            turn_id=turn_id,
            scope_key=scope_key,
            retention_user_turns=retention_user_turns,
            input_id=input_id,
        )

    def advance_tool_result_clock(
        self,
        *,
        turn_id: str,
        clock_id: str,
        retention_steps: int | None = None,
    ) -> LogicalExecutionContext:
        """Advance the logical input clock; output files do not expire by this clock.

        Resident Pal advances the same backend with semantic user inputs.
        Autonomous runtimes such as Bunshin may instead advance it per tool
        call without changing L1 or coroutine state.
        """

        context = self.logical_context_for_turn(turn_id)
        return self.execution_sessions.begin_turn(
            runtime_root=self.runtime_root,
            turn_id=turn_id,
            scope_key=context.execution_lifetime_id,
            retention_user_turns=retention_steps,
            input_id=clock_id,
        )

    def logical_context_for_turn(self, turn_id: str | None) -> LogicalExecutionContext:
        return self.execution_sessions.context_for_turn(turn_id)

    def retire_tool_results(
        self,
        *,
        turn_id: str | None,
        result_ids: tuple[str, ...],
        execution_lifetime_id: str = "",
    ) -> tuple[str, ...]:
        """Retire file-read authority; L1 ownership separately retires output files."""

        normalized = tuple(
            result_id
            for result_id in (str(item or "").strip() for item in result_ids)
            if result_id
        )
        if not normalized:
            return ()
        lifetime = str(execution_lifetime_id or "").strip()
        if lifetime:
            return self.logical_state.retire_results(
                execution_lifetime_id=lifetime,
                result_ids=normalized,
            )
        context = self.logical_context_for_turn(turn_id)
        return self.logical_state.retire_results(
            execution_lifetime_id=context.execution_lifetime_id,
            result_ids=normalized,
        )

    def commit_tool_delivery(
        self,
        *,
        turn_id: str | None,
        context_delivery: dict[str, Any] | None,
        result_id: str = "",
    ) -> LogicalExecutionContext:
        """Commit a tool delivery after its result has entered L1."""

        context = self.logical_context_for_turn(turn_id)
        manifest = FileDeliveryManifest.from_dict(context_delivery)
        if manifest is None:
            return context
        delivery = manifest.to_dict()
        delivery["result_id"] = str(result_id or manifest.replay_result_ref)
        return self.logical_state.record_delivery(
            execution_lifetime_id=context.execution_lifetime_id,
            delivery=delivery,
        )

    def discard_uncommitted_tool_delivery(
        self,
        *,
        turn_id: str,
        result_ref: str,
    ) -> None:
        context = self.logical_context_for_turn(turn_id)
        self.result_snapshots.finish_delivery(lifetime=context.execution_lifetime_id, call_id=result_ref)

    def list_tool_specs(self) -> list[dict[str, Any]]:
        generation = self.registry_generation
        records = {**generation.direct_aliases, **generation.indirect_aliases}
        return [self._tool_spec_from_record(records[alias]) for alias in sorted(records)]

    def get_tool_spec(self, name: str) -> dict[str, Any] | None:
        record = self.registry_generation.record_for_alias(str(name or "").strip())
        if record is None:
            return None
        return self._tool_spec_from_record(record)

    @staticmethod
    def _tool_spec_from_record(record: CompiledToolRecord) -> dict[str, Any]:
        return {
            "name": record.alias,
            "display_name": record.alias,
            "family": record.family,
            "purpose": record.guidance.purpose,
            "module": record.module_id,
            "description": record.compiled_description,
            "search_text": record.search_document,
            "invocation_mode": record.execution.invocation_mode.value,
            "input_schema": dict(record.input_schema),
            "output_schema": dict(record.output_schema),
        }

    def list_capability_specs(self) -> list[dict[str, Any]]:
        specs: list[dict[str, Any]] = []
        for name in sorted(self.compiled_capability_index.records):
            descriptor = self.compiled_capability_index.records[name]
            specs.append(_capability_spec_payload(descriptor))
        return specs

    def get_capability_spec(self, name: str) -> dict[str, Any] | None:
        descriptor = self._resolve_descriptor(name)
        if isinstance(descriptor, CapabilityResult):
            descriptor = self._first_descriptor_match(name)
        if descriptor is not None:
            return _capability_spec_payload(descriptor)
        return None

    def has_registered_capability(self, name: str) -> bool:
        canonical_path = self.resolve_capability_address(name)
        return bool(self.compiled_capability_index.by_canonical.get(canonical_path))

    def _first_descriptor_match(self, name: str) -> CapabilityDescriptor | None:
        raw = str(name or "").strip()
        direct = self.compiled_capability_index.records.get(raw)
        if direct is not None:
            return direct
        canonical_path = self.resolve_capability_address(raw)
        for record_id in self.compiled_capability_index.by_canonical.get(canonical_path, []):
            descriptor = self.compiled_capability_index.records.get(record_id)
            if descriptor is not None:
                return descriptor
        return None

    def hydrate_module_handle(self, handle: "ModuleHandle") -> None:
        provider = handle.introspection_provider
        if provider is None:
            return
        handle.mounted_subtree = compile_provider_subtree(
            provider,
            module_id=handle.module_id,
            lifecycle_scope=handle.tier,
            detachable=handle.detachable,
        )
        build_dynamic_subtree = getattr(provider, "build_mounted_subtree", None)
        if callable(build_dynamic_subtree):
            dynamic = build_dynamic_subtree(
                module_id=handle.module_id,
                lifecycle_scope=handle.tier,
                detachable=handle.detachable,
            )
            if dynamic is not None:
                handle.mounted_subtree.nodes.extend(dynamic.nodes)
                handle.mounted_subtree.descriptors.extend(dynamic.descriptors)
                handle.mounted_subtree.bound_actions.extend(dynamic.bound_actions)
                handle.mounted_subtree.node_ids.extend(dynamic.node_ids)
                handle.mounted_subtree.bound_action_keys.extend(dynamic.bound_action_keys)
                handle.mounted_subtree.search_record_ids.extend(dynamic.search_record_ids)
            return

    def _publish_native_registry(self, expected: int, candidate: ToolRegistryGeneration) -> bool:
        owner = self.native_registry_owner
        if owner is None:
            return False
        mounts: list[NativeMountAdmission] = []
        for subtree in candidate.mounted_subtrees.values():
            mount = subtree.admission
            if not isinstance(mount, NativeMountAdmission):
                raise NativeGateError("publish registry mount type", GateCode.WRONG_MOUNT)
            mounts.append(mount)
        owner.publish_registry(expected, candidate.generation_id, tuple(mounts))
        return True

    def publish_staged_registry(self) -> bool:
        """Commit the staged extension surface at the same boundary as the slot swap."""
        with self._registry_lock:
            expected = self._staged_registry_base
            if expected is None:
                return False
            if not self._publish_native_registry(expected, self._registry_generation):
                raise RuntimeError("staged native registry lost its owner")
            self._staged_registry_base = None
            return True

    def mount_subtree(self, handle: "ModuleHandle", *, retire_replaced: bool = True) -> list[str]:
        subtree = handle.mounted_subtree
        if subtree is None:
            return []
        with self._registry_lock:
            if subtree.mounted:
                return [descriptor.name for descriptor in subtree.descriptors]
            if self._staged_registry_base is not None:
                raise RuntimeError("cannot modify an uncommitted registry generation")
            current = self._registry_generation
            prepared = self._prepared_subtree(subtree)
            try:
                mounted = dict(current.mounted_subtrees)
                mounted[subtree.module_id] = prepared
                candidate = compile_registry_generation(
                    generation_id=current.generation_id + 1,
                    mounted_subtrees=mounted,
                    dispatch_factory=current.dispatch_factory, result_rules=current.result_rules, catalog_factory=current.catalog_factory,
                )
                if self._frozen_tool_surface is not None:
                    self._frozen_tool_surface.validate(candidate)
                if retire_replaced:
                    if not self._publish_native_registry(current.generation_id, candidate):
                        previous = current.mounted_subtrees.get(subtree.module_id)
                        if previous is not None:
                            previous.admission.live = False
                elif self.native_registry_owner is not None:
                    # A prepared candidate is uncallable until ExecutionSlot
                    # commits it. Do not revoke the existing owner by staging.
                    self._staged_registry_base = current.generation_id
            except BaseException as error:
                self._discard_prepared_mount(prepared, error)
                raise
            self._registry_generation = candidate
            subtree.bound_actions[:] = prepared.bound_actions
            subtree.admission = prepared.admission
            subtree.mounted = True
        return [descriptor.name for descriptor in subtree.descriptors]

    def unmount_subtree(self, handle: "ModuleHandle") -> list[str]:
        return self.unmount_subtrees((handle,))

    def revoke_subtree_admission(self, handle: "ModuleHandle") -> None:
        """Close a failed owner's entry even if registry reconstruction fails.

        Keep the mounted marker so withdrawal can later remove its metadata.
        The handle owns only its incarnation's token, never a replacement's.
        """
        with self._registry_lock:
            if handle.mounted_subtree is not None:
                handle.mounted_subtree.admission.live = False

    def unmount_subtrees(self, handles) -> list[str]:
        """Withdraw a dependency closure atomically, revoking its admission."""
        with self._registry_lock:
            if self._staged_registry_base is not None:
                raise RuntimeError("cannot modify an uncommitted registry generation")
            current = self._registry_generation
            mounted = dict(current.mounted_subtrees)
            removed = []
            for handle in handles:
                subtree = handle.mounted_subtree
                if subtree is None or not subtree.mounted:
                    continue
                present = mounted.get(subtree.module_id)
                if present is None:
                    continue
                # A stale handle must never withdraw a replacement with the
                # same module/key. Frozen copies preserve mount authority.
                if present.admission is not subtree.admission:
                    continue
                mounted.pop(subtree.module_id)
                removed.append((subtree, present))
            if not removed:
                return []
            candidate = compile_registry_generation(
                generation_id=current.generation_id + 1, mounted_subtrees=mounted,
                dispatch_factory=current.dispatch_factory, result_rules=current.result_rules, catalog_factory=current.catalog_factory,
            )
            native_committed = self._publish_native_registry(current.generation_id, candidate)
            for subtree, present in removed:
                if not native_committed:
                    present.admission.live = False
                subtree.mounted = False
            self._registry_generation = candidate
            return [name for subtree, _ in removed for name in subtree.search_record_ids]

    def _prepared_subtree(self, subtree: MountedSubtreeHandle, *, private: bool = False) -> MountedSubtreeHandle:
        prepared = MountedSubtreeHandle(module_id=subtree.module_id)
        owner = self.native_registry_owner
        if owner is not None:
            prepared.admission = owner.prepare_mount(private=private)
        try:
            prepared.nodes.extend(subtree.nodes)
            prepared.descriptors.extend(subtree.descriptors)
            prepared.bound_actions.extend(replace(action, admission=prepared.admission) for action in subtree.bound_actions)
            prepared.node_ids.extend(subtree.node_ids)
            prepared.bound_action_keys.extend(subtree.bound_action_keys)
            prepared.search_record_ids.extend(subtree.search_record_ids)
        except BaseException as error:
            self._discard_prepared_mount(prepared, error)
            raise
        return prepared

    @staticmethod
    def _discard_prepared_mount(prepared: MountedSubtreeHandle, error: BaseException) -> None:
        try:
            prepared.admission.live = False
        except Exception as cleanup:
            error.add_note(f"Prepared mount cleanup failed: {cleanup}")

    def invoke_direct_tool(
        self,
        call: ToolCallIR,
        *,
        allow_tools: bool = True,
        budget: ToolCallBudget | None = None,
        turn_id: str | None = None,
        generation: ToolRegistryGeneration | None = None,
    ) -> ToolInvocationResult:
        captured = generation or self.registry_generation
        return self._invoke_tool_record_sync(
            captured,
            call,
            invocation_mode=InvocationMode.DIRECT,
            allow_tools=allow_tools,
            budget=budget,
            turn_id=turn_id,
        )

    def invoke_indirect_tool(
        self,
        call: ToolCallIR,
        *,
        allow_tools: bool = True,
        budget: ToolCallBudget | None = None,
        turn_id: str | None = None,
        generation: ToolRegistryGeneration | None = None,
    ) -> ToolInvocationResult:
        captured = generation or self.registry_generation
        return self._invoke_tool_record_sync(
            captured,
            call,
            invocation_mode=InvocationMode.INDIRECT,
            allow_tools=allow_tools,
            budget=budget,
            turn_id=turn_id,
        )

    async def invoke_direct_tool_async(
        self,
        call: ToolCallIR,
        *,
        allow_tools: bool = True,
        budget: ToolCallBudget | None = None,
        turn_id: str | None = None,
        generation: ToolRegistryGeneration | None = None,
    ) -> ToolInvocationResult:
        captured = generation or self.registry_generation
        return await self._invoke_tool_record_async(
            captured,
            call,
            invocation_mode=InvocationMode.DIRECT,
            allow_tools=allow_tools,
            budget=budget,
            turn_id=turn_id,
        )

    async def invoke_indirect_tool_async(
        self,
        call: ToolCallIR,
        *,
        allow_tools: bool = True,
        budget: ToolCallBudget | None = None,
        turn_id: str | None = None,
        generation: ToolRegistryGeneration | None = None,
    ) -> ToolInvocationResult:
        captured = generation or self.registry_generation
        return await self._invoke_tool_record_async(
            captured,
            call,
            invocation_mode=InvocationMode.INDIRECT,
            allow_tools=allow_tools,
            budget=budget,
            turn_id=turn_id,
        )

    def invoke_model_tool(
        self, call: ToolCallIR, *, allow_tools: bool = True,
        budget: ToolCallBudget | None = None, turn_id: str | None = None,
        generation: ToolRegistryGeneration | None = None,
    ) -> ToolInvocationResult:
        captured = generation or self.registry_generation
        return self._invoke_tool_record_sync(
            captured, call, invocation_mode=None,
            allow_tools=allow_tools, budget=budget, turn_id=turn_id,
        )

    async def invoke_model_tool_async(
        self, call: ToolCallIR, *, allow_tools: bool = True,
        budget: ToolCallBudget | None = None, turn_id: str | None = None,
        generation: ToolRegistryGeneration | None = None,
    ) -> ToolInvocationResult:
        captured = generation or self.registry_generation
        return await self._invoke_tool_record_async(
            captured, call, invocation_mode=None,
            allow_tools=allow_tools, budget=budget, turn_id=turn_id,
        )

    def _invoke_tool_record_sync(
        self,
        generation: ToolRegistryGeneration,
        call: ToolCallIR,
        *,
        invocation_mode: InvocationMode | None,
        allow_tools: bool,
        budget: ToolCallBudget | None,
        turn_id: str | None,
    ) -> ToolInvocationResult:
        result = self._invoke_tool_record_unfinalized_sync(
            generation,
            call,
            invocation_mode=invocation_mode,
            allow_tools=allow_tools,
            budget=budget,
            turn_id=turn_id,
        )
        return self._finalize_invocation_result(generation, call, result, budget=budget, turn_id=turn_id)

    def _invoke_tool_record_unfinalized_sync(
        self,
        generation: ToolRegistryGeneration,
        call: ToolCallIR,
        *,
        invocation_mode: InvocationMode | None,
        allow_tools: bool,
        budget: ToolCallBudget | None,
        turn_id: str | None,
    ) -> ToolInvocationResult:
        resolved = self._resolve_invocation_record(generation, call, invocation_mode=invocation_mode)
        if isinstance(resolved, RejectedResult):
            return resolved
        record = resolved
        validated = self._validate_invocation_input(record, call.args)
        if isinstance(validated, RejectedResult):
            return validated
        special = self._invoke_facade_builtin_sync(
            generation,
            record,
            call,
            validated,
            allow_tools=allow_tools,
            budget=budget,
            turn_id=turn_id,
        )
        if special is not None:
            # Builtin results flow to the invoke-level finalizer together
            # with every other exit; call_tool recursion finalizes once
            # inside its own wrapper and is returned idempotently here.
            return special
        if not allow_tools:
            return rejection(
                "finalization_only",
                "tool execution disabled in finalization mode",
                retry=RetryDirective.DO_NOT_RETRY,
            )
        binding = self._resolve_record_binding(generation, record, validated)
        if isinstance(binding, RejectedResult):
            return binding
        try:
            with self._binding_gate_sync(record.execution, binding.admission) as admitted:
                if not admitted:
                    return self._withdrawn_record_binding(record)
                raw = self._call_record_sync(
                    record, binding, call, validated, turn_id, budget, allow_tools
                )
            return self._normalize_invocation_result(
                record,
                call,
                raw,
                budget=budget,
                turn_id=turn_id,
            )
        except ToolRejectedError as exc:
            return self._rejected_error_result(exc)
        except Exception as exc:
            return self._handler_exception_result(record, exc)

    async def _invoke_tool_record_async(
        self,
        generation: ToolRegistryGeneration,
        call: ToolCallIR,
        *,
        invocation_mode: InvocationMode | None,
        allow_tools: bool,
        budget: ToolCallBudget | None,
        turn_id: str | None,
    ) -> ToolInvocationResult:
        result = await self._invoke_tool_record_unfinalized_async(
            generation,
            call,
            invocation_mode=invocation_mode,
            allow_tools=allow_tools,
            budget=budget,
            turn_id=turn_id,
        )
        return self._finalize_invocation_result(generation, call, result, budget=budget, turn_id=turn_id)

    async def _invoke_tool_record_unfinalized_async(
        self,
        generation: ToolRegistryGeneration,
        call: ToolCallIR,
        *,
        invocation_mode: InvocationMode | None,
        allow_tools: bool,
        budget: ToolCallBudget | None,
        turn_id: str | None,
    ) -> ToolInvocationResult:
        resolved = self._resolve_invocation_record(generation, call, invocation_mode=invocation_mode)
        if isinstance(resolved, RejectedResult):
            return resolved
        record = resolved
        validated = self._validate_invocation_input(record, call.args)
        if isinstance(validated, RejectedResult):
            return validated
        special = await self._invoke_facade_builtin_async(
            generation,
            record,
            call,
            validated,
            allow_tools=allow_tools,
            budget=budget,
            turn_id=turn_id,
        )
        if special is not None:
            # Builtin results flow to the invoke-level finalizer together
            # with every other exit; call_tool recursion finalizes once
            # inside its own wrapper and is returned idempotently here.
            return special
        if not allow_tools:
            return rejection(
                "finalization_only",
                "tool execution disabled in finalization mode",
                retry=RetryDirective.DO_NOT_RETRY,
            )
        binding = self._resolve_record_binding(generation, record, validated)
        if isinstance(binding, RejectedResult):
            return binding
        try:
            async with self._binding_gate_async(record.execution, binding.admission) as admitted:
                if not admitted:
                    return self._withdrawn_record_binding(record)
                raw = await self._call_record_async(
                    record, binding, call, validated, turn_id, budget, allow_tools
                )
            return self._normalize_invocation_result(
                record,
                call,
                raw,
                budget=budget,
                turn_id=turn_id,
            )
        except ToolRejectedError as exc:
            return self._rejected_error_result(exc)
        except Exception as exc:
            return self._handler_exception_result(record, exc)

    @staticmethod
    def _withdrawn_record_binding(record: CompiledToolRecord) -> RejectedResult:
        return rejection(
            "unknown_tool",
            f"tool entry was withdrawn before admission: {record.alias}",
            retry=RetryDirective.CORRECT_INPUT,
            affordances=[ToolAffordance(
                tool="search_tools", arguments={"query": record.alias},
                reason="The selected entry was withdrawn; rediscover the current tool before retrying.",
            )],
        )

    @staticmethod
    def _resolve_invocation_record(
        generation: ToolRegistryGeneration,
        call: ToolCallIR,
        *,
        invocation_mode: InvocationMode | None,
    ) -> CompiledToolRecord | RejectedResult:
        alias = str(call.name or "").strip()
        if invocation_mode is None:
            status, record, invocation_mode = generation.dispatch.select_model(call.name, alias)
        else:
            status, record = generation.dispatch.select(alias, invocation_mode)
        if status is DispatchCode.OK:
            if record is None:
                raise RuntimeError("execution route receipt has no record")
            return record
        if status is DispatchCode.WRONG_MODE:
            if record is None:
                raise RuntimeError("execution wrong-mode receipt has no record")
            wrong_record = record
            if invocation_mode is InvocationMode.DIRECT:
                affordance = ToolAffordance(
                    tool="call_tool",
                    arguments={"name": alias, "args": dict(call.args)},
                    reason="This tool is indirect and must be invoked through call_tool.",
                )
            else:
                affordance = ToolAffordance(
                    tool=alias,
                    arguments=dict(call.args),
                    reason="This tool is direct and must be invoked as a provider tool.",
                )
            return rejection(
                "wrong_invocation_mode",
                f"tool {alias!r} uses {wrong_record.execution.invocation_mode.value} invocation",
                retry=RetryDirective.CORRECT_INPUT,
                affordances=[affordance],
                details={"correct_invocation_mode": wrong_record.execution.invocation_mode.value},
            )
        if status is not DispatchCode.UNKNOWN_ALIAS:
            raise RuntimeError("unexpected execution route refusal")
        return rejection(
            "unknown_tool",
            f"unknown tool alias: {alias}",
            retry=RetryDirective.CORRECT_INPUT,
            affordances=[
                ToolAffordance(
                    tool="search_tools",
                    arguments={"query": alias},
                    reason="Aliases are generation-scoped; search the current registry instead of guessing a canonical path.",
                )
            ],
        )

    @staticmethod
    def _validate_invocation_input(
        record: CompiledToolRecord,
        args: dict[str, Any],
    ) -> BaseModel | dict[str, Any] | RejectedResult:
        try:
            if record.is_mcp:
                Draft202012Validator(record.input_schema).validate(dict(args or {}))
                return dict(args or {})
            if record.input_model is None:
                raise TypeError("internal tool has no InputModel")
            return record.input_model.model_validate(dict(args or {}), strict=True)
        except (ValidationError, JsonSchemaValidationError, TypeError) as exc:
            details = (
                validation_error_details(exc)
                if isinstance(exc, ValidationError)
                else {"validation_error": str(exc)}
            )
            error = render_invalid_arguments(record.alias, exc, record.input_schema)
            if record.native_function:
                contract = native_input_contract(record.input_schema)
                details["input_schema"] = contract
                error += "\nJSON objects must not be stringified. Supply the required nested fields."
            return rejection(
                "invalid_arguments",
                error,
                retry=RetryDirective.CORRECT_INPUT,
                details=details,
            )

    @staticmethod
    def _resolve_record_binding(
        generation: ToolRegistryGeneration,
        record: CompiledToolRecord,
        validated: BaseModel | dict[str, Any],
    ) -> BoundCapabilityAction | RejectedResult:
        target_argument = str(record.binding.descriptor.metadata.get("target_argument") or "")
        if not target_argument:
            return record.binding
        args = _invocation_args(validated)
        target_name = str(args.get(target_argument) or "").strip()
        binding = generation.canonical_bindings.get(record.canonical_path, target_name)
        if binding is not None:
            return binding
        available_names = list(generation.dispatch.targets(record.canonical_path))
        discovery_alias = _target_discovery_alias(record.binding.descriptor)
        discovery_record = generation.record_for_alias(discovery_alias) if discovery_alias else None
        affordances: list[ToolAffordance] = []
        if discovery_record is not None:
            if discovery_record.execution.invocation_mode is InvocationMode.DIRECT:
                affordances.append(
                    ToolAffordance(
                        tool=discovery_alias,
                        arguments={},
                        reason=f"List valid {record.binding.descriptor.target_kind} names before retrying.",
                    )
                )
            else:
                affordances.append(
                    ToolAffordance(
                        tool="call_tool",
                        arguments={"name": discovery_alias, "args": {}},
                        reason=f"List valid {record.binding.descriptor.target_kind} names before retrying.",
                    )
                )
        return rejection(
            "unknown_target",
            (f"unknown {record.binding.descriptor.target_kind} name for {record.alias}: {target_name!r}. "
             f"Valid {target_argument} values: {diagnostic_text(', '.join(available_names[:20]) or '(none)')}"
             + ("; additional names available through discovery." if len(available_names) > 20 else "")),
            retry=RetryDirective.CORRECT_INPUT,
            affordances=affordances,
            details={"argument": target_argument, "available_names": available_names},
        )

    def _invoke_facade_builtin_sync(
        self,
        generation: ToolRegistryGeneration,
        record: CompiledToolRecord,
        call: ToolCallIR,
        validated: BaseModel | dict[str, Any],
        *,
        allow_tools: bool,
        budget: ToolCallBudget | None,
        turn_id: str | None,
    ) -> ToolInvocationResult | None:
        args = validated.model_dump(mode="python") if isinstance(validated, BaseModel) else dict(validated)
        if record.alias == "search_tools":
            payload = self._search_generation(generation, args)
            return self._complete_builtin(record, payload, llm_text=render_tool_search(generation, payload))
        if record.alias == "man_tool":
            payload = self._read_generation_tool(generation, str(args.get("name") or ""))
            if payload is None:
                return rejection(
                    "unknown_tool",
                    f"unknown tool alias: {args.get('name')}",
                    affordances=[ToolAffordance(tool="search_tools", arguments={"query": args.get("name") or ""}, reason="Search current aliases.")],
                )
            return self._complete_builtin(record, payload, llm_text=render_tool_definition(payload, view=args.get("view", "input")))
        if record.alias == "call_tool":
            target = new_tool_call(
                call_id=call.call_id,
                name=str(args.get("name") or ""),
                arguments=dict(args.get("args") or {}),
            )
            return self._invoke_tool_record_sync(
                generation,
                target,
                invocation_mode=InvocationMode.INDIRECT,
                allow_tools=allow_tools,
                budget=budget,
                turn_id=turn_id,
            )
        return None

    async def _invoke_facade_builtin_async(
        self,
        generation: ToolRegistryGeneration,
        record: CompiledToolRecord,
        call: ToolCallIR,
        validated: BaseModel | dict[str, Any],
        *,
        allow_tools: bool,
        budget: ToolCallBudget | None,
        turn_id: str | None,
    ) -> ToolInvocationResult | None:
        args = validated.model_dump(mode="python") if isinstance(validated, BaseModel) else dict(validated)
        if record.alias == "search_tools":
            payload = self._search_generation(generation, args)
            return self._complete_builtin(record, payload, llm_text=render_tool_search(generation, payload))
        if record.alias == "man_tool":
            payload = self._read_generation_tool(generation, str(args.get("name") or ""))
            if payload is None:
                return rejection(
                    "unknown_tool",
                    f"unknown tool alias: {args.get('name')}",
                    affordances=[ToolAffordance(tool="search_tools", arguments={"query": args.get("name") or ""}, reason="Search current aliases.")],
                )
            return self._complete_builtin(record, payload, llm_text=render_tool_definition(payload, view=args.get("view", "input")))
        if record.alias == "call_tool":
            target = new_tool_call(
                call_id=call.call_id,
                name=str(args.get("name") or ""),
                arguments=dict(args.get("args") or {}),
            )
            return await self._invoke_tool_record_async(
                generation,
                target,
                invocation_mode=InvocationMode.INDIRECT,
                allow_tools=allow_tools,
                budget=budget,
                turn_id=turn_id,
            )
        return None

    @staticmethod
    def _search_generation(generation: ToolRegistryGeneration, args: dict[str, Any]) -> dict[str, Any]:
        result = ExecutionRuntime._search_scoped_generation(generation, args)
        applied = result["applied_filters"]
        namespace = applied.get("namespace")
        alternate_namespace = {"operation": "introspection", "introspection": "operation"}.get(namespace)
        if not alternate_namespace or not applied.get("query") or result["hits"] or result.get("suggestions"):
            return result

        # A namespace is a registry classification, not a read/write promise.
        # Recover callable contracts separately without changing any other filter
        # or promoting an out-of-namespace tool to a strict hit.
        retry = ExecutionRuntime._search_scoped_generation(generation, {**args, "namespace": alternate_namespace})
        alternatives = retry["hits"][:3]
        if alternatives:
            result.pop("directory", None)
            result.pop("available_domains", None)
            result.pop("filter_suggestions", None)
            result["suggestions"] = [
                {"alias": hit["alias"], "purpose": hit["purpose"],
                 "matched_terms": hit.get("matched_terms", []), "unmatched_terms": hit.get("unmatched_terms", []),
                 "contract": hit}
                for hit in alternatives
            ]
            result["usage_hint"] = (
                f"No hits in namespace={namespace}. Suggestions keep the other filters. "
                "If the namespace is required, ignore them; otherwise review the contracts and invoke if suitable."
            )
        return result

    @staticmethod
    def _search_scoped_generation(generation: ToolRegistryGeneration, args: dict[str, Any]) -> dict[str, Any]:
        from pal.execution.domain_search import search_domain

        catalog = generation.catalog if isinstance(generation, ToolRegistryGeneration) else None
        if normalize_domain(str(args.get("domain") or "")):
            return search_domain(generation, args, catalog=catalog)
        result = ExecutionRuntime._search_keywords(generation, args)
        if not result["hits"] and str(args.get("query") or "").strip():
            purpose_result = search_domain(generation, args, catalog=catalog)
            if purpose_result["hits"]:
                return purpose_result
        return result

    @staticmethod
    def _search_keywords(generation: ToolRegistryGeneration, args: dict[str, Any]) -> dict[str, Any]:
        """Conservative keyword stage; the caller adds purpose recall on a miss."""
        raw_query = str(args.get("query") or "").strip()
        query = raw_query.lower()
        domain = normalize_domain(str(args.get("domain") or ""))
        namespace = str(args.get("namespace") or "").strip().lower()
        namespace = {"inspect": "introspection", "action": "operation"}.get(namespace, namespace)
        family = str(args.get("family") or "").strip().lower()
        module_id = str(args.get("module_name") or args.get("module_id") or "").strip().lower()
        tags = {
            str(item).strip().lower()
            for item in list(args.get("tags") or ())
            if str(item).strip()
        }
        catalog = generation.catalog if isinstance(generation, ToolRegistryGeneration) else None
        records = catalog.lexical_records if catalog is not None else generation.search_records
        selection = catalog.select(CatalogQuery(domain, namespace, family, module_id, query, tuple(sorted(tags)))) if catalog is not None else None
        selected = frozenset(selection.aliases) if selection is not None else None
        include_facets = bool(args.get("facets", False))
        browse_directory = not raw_query
        directory_records = []
        explicit_limit = args.get("top_k") is not None or args.get("limit") is not None
        try:
            limit = min(5, max(1, int(args.get("top_k") or args.get("limit") or 3)))
        except (TypeError, ValueError):
            limit = 3
        terms = set(tool_search_terms(query))
        native_plan = None
        if catalog is not None and catalog.ranker is not None:
            if selection is None:
                raise RuntimeError("native search rank has no captured visibility selection")
            native_plan = catalog.ranker.keywords(RankQuery(
                raw_query, query, domain, tuple(sorted(set(tool_search_terms(domain)))),
                tuple(sorted(terms)), selection.aliases,
            ))
            filtered_records = {alias: records[alias] for alias in selection.aliases}
            directory_records = [{"alias": alias, "purpose": item.get("purpose", "")}
                                 for alias, item in filtered_records.items()] if domain else []
            available_domains = set(selection.domains)
            query_matches = [records[alias] for alias in native_plan.query_matches]
            scored = []
            for row in native_plan.rows:
                item = records[row.alias]
                hit = {"alias": row.alias, "namespace": item.get("namespace"),
                       "module_id": item.get("module_id"), "family": item.get("family"), "score": row.score}
                if row.show_evidence:
                    hit["matched_terms"] = list(row.matched)
                    hit["unmatched_terms"] = list(row.unmatched)
                scored.append(((0, 0, row.tier, 0), row.alias, hit))
            near_matches = []
        else:
            score_base = max(6, len(terms) + 1)
            scored = []
            near_matches = []
            filtered_records = {}
            known_words = set()
            available_domains = set(selection.domains) if selection is not None else set()
            for alias, item in records.items():
                if selection is None:
                    available_domains.add(item.get("domain") or tool_domain(alias, str(item.get("module_id") or "")))
                known_words.update(tool_search_terms(alias))
                known_words.update(item.get("search_terms", item.get("search_objects", ())))
                for rule in item.get("search_term_rules", ()):
                    known_words.update(rule["terms"])
            purpose_scores = {} if browse_directory else purpose_relevance({
                alias: item for alias, item in records.items()
                if not domain or (item.get("domain") or tool_domain(alias, str(item.get("module_id") or ""))) == domain
            }, terms)
            query_matches: list[dict[str, Any]] = []
            for alias, item in records.items():
                item_domain = item.get("domain") or tool_domain(alias, str(item.get("module_id") or "").lower())
                alias_text = alias.lower()
                alias_terms = set(tool_search_terms(alias_text))
                object_terms = query_vocabulary(item, terms)
                object_matches = terms & object_terms
                alias_matches = terms & alias_terms
                matched_terms = alias_matches | object_matches
                coverage = len(matched_terms)
                # Preserve exact and complete structured matches before purpose retrieval.
                if raw_query and alias == raw_query:
                    tier = 6
                elif query and alias_text == query:
                    tier = 5
                elif terms and (terms == alias_terms or (
                        terms - object_terms == alias_terms - object_terms
                        and terms & object_terms and alias_terms & object_terms)):
                    tier = 4
                elif terms and alias_matches | object_matches == terms:
                    tier = 3
                else:
                    tier = 0
                if selected is not None:
                    filters_match = alias in selected
                else:
                    filters_match = not ((domain and item_domain != domain)
                        or (namespace and str(item.get("namespace") or "").lower() != namespace)
                        or (family and str(item.get("family") or "").lower() != family)
                        or (module_id and str(item.get("module_id") or "").lower() != module_id)
                        or (tags and not tags.issubset(str(tag).lower() for tag in item.get("tags", ()))))
                if filters_match:
                    filtered_records[alias] = item
                if filters_match and domain:
                    directory_records.append({"alias": alias, "purpose": item.get("purpose", "")})
                if browse_directory or (query and not terms and alias_text != query):
                    continue
                scope_terms = set(item.get("search_scope_terms", ()))
                scope_match = int(not scope_terms or bool(terms & scope_terms))
                purpose_score, purpose_matches = purpose_scores.get(alias, (0.0, set()))
                meaningful = terms - PURPOSE_STOP_WORDS
                evidence = matched_terms | purpose_matches
                # Purpose can establish relevance even when incidental words miss.
                # Known actions and conditional aliases cannot be silently discarded.
                blocked_conditions = {word for rule in item.get("search_term_rules", ())
                                      if not terms.intersection(rule["requires_any"])
                                      for word in rule["terms"]}
                action_evidence = (
                    (matched_terms & ACTION_WORDS)
                    | (terms & set(tool_search_terms(alias.split('_', 1)[0])))
                    | purpose_action_evidence(alias, str(item.get("purpose") or ""), terms)
                )
                purpose_candidate = (
                    bool(purpose_matches - matched_terms)
                    and len(evidence & meaningful) >= 2
                    and (domain or (matched_terms - ACTION_WORDS - {item_domain})
                         or len(purpose_matches - ACTION_WORDS) >= 2)
                    and len(evidence & meaningful) / max(1, len(meaningful)) >= .6
                    and not ((terms & ACTION_WORDS) - action_evidence)
                    and not (meaningful - evidence - {"current", "local", "exact", "valid", "requested", "specific"})
                    and not (terms & blocked_conditions)
                    and not terms.intersection({"not", "never", "without"})
                )
                anchored_partial = (
                    bool(domain) or bool(matched_terms - ACTION_WORDS - {item_domain})
                    or len(purpose_matches - ACTION_WORDS) >= 2
                ) and partial_query_match(
                    terms, evidence, action_evidence, domain=domain,
                    owner=item_domain, blocked=blocked_conditions,
                )
                if not tier and (purpose_candidate or anchored_partial):
                    tier = 2
                if terms and not tier:
                    missing = terms - matched_terms
                    if (filters_match and coverage + bool(domain) >= 2
                            and fuzzy_query_matches(alias, terms, alias_terms | object_terms, missing, known_words, domain=domain)
                            and matched_terms.intersection(item.get("search_objects", ()))):
                        near_matches.append(((coverage, scope_match), alias, {
                            "alias": alias, "purpose": item.get("purpose", ""),
                            "matched_terms": sorted(matched_terms), "unmatched_terms": sorted(missing),
                        }))
                    continue
                query_matches.append(item)
                if not filters_match:
                    continue
                # This vocabulary belongs to the harness, not the model contract.
                hit = {"alias": alias, "namespace": item.get("namespace"), "module_id": item.get("module_id"), "family": item.get("family")}
                # Preserve structural specificity as a ranking boost.
                rank = (max(0, tier - 4), coverage, tier, scope_match)
                score = 0
                for component in rank:
                    score = score * score_base + component
                # Exact aliases retain absolute priority. For lexical candidates,
                # purpose relevance is primary and structured coverage adds a boost.
                if tier == 2:
                    unmatched = meaningful - evidence
                    score = max(0, round(1000 * purpose_score) + coverage * 250
                                + scope_match * 50 - len(unmatched) * 150)
                    if unmatched:
                        hit['matched_terms'] = sorted(evidence & meaningful)
                        hit['unmatched_terms'] = sorted(unmatched)
                elif tier >= 3:
                    score += 10000000 * max(1, tier - 3)
                hit["score"] = score
                scored.append((rank, alias, hit))
            scored.sort(key=lambda row: (-row[-1]["score"], row[1]))
        candidates = scored
        if not explicit_limit and scored and scored[0][0][2] >= 3:
            # A precise match should not be padded with weaker neighbours.
            # An explicit limit allows broader discovery when requested.
            candidates = [row for row in scored if row[-1]["score"] == scored[0][-1]["score"]]
        hits = [
            {**{key: value for key, value in generation.search_records[row[1]].items() if key not in INDEX_FIELDS},
             **{key: value for key, value in row[-1].items() if key not in {"alias", "namespace", "module_id", "family"}}}
            for row in candidates[:limit]
        ]
        result: dict[str, Any] = {
            "hits": hits,
            "total_count": len(scored),
            "returned_count": len(hits),
            "top_k": limit,
            "truncated": len(candidates) > len(hits),
            "omitted_weaker_count": len(scored) - len(candidates),
            "applied_filters": {
                key: value
                for key, value in {
                    "query": query,
                    "domain": domain,
                    "namespace": namespace,
                    "family": family,
                    "module_id": module_id,
                    "tags": sorted(tags) if tags else None,
                }.items()
                if value
            },
        }
        if include_facets:
            result["facets"] = _search_facets(row[-1] for row in scored)
            if result["truncated"]:
                result["usage_hint"] = "Narrow with namespace, module_name, family, or tags."
        if domain and domain not in available_domains:
            result["available_domains"] = sorted(available_domains - {""})
            result["usage_hint"] = (
                "Unknown or unavailable domain. No other bucket was searched. "
                "Choose an operation-owner domain from available_domains, or explicitly omit domain "
                "for broad discovery. Target instance names are invocation arguments, not domains."
            )
        elif not scored and query_matches:
            result["filter_suggestions"] = _search_facets(query_matches)
            result["usage_hint"] = (
                "The query matches tools, but the supplied filters exclude them. "
                "Remove or correct filters using filter_suggestions; family is not module_name."
            )
        elif not scored:
            near_matches.sort(key=lambda row: (-row[0][0], -row[0][1], row[1]))
            if native_plan is not None:
                suggestions = [{"alias": row.alias, "purpose": records[row.alias].get("purpose", ""),
                                "matched_terms": list(row.matched), "unmatched_terms": list(row.unmatched),
                                "retrieval_sources": list(row.sources), "score": row.score}
                               for row in native_plan.suggestions]
            else:
                suggestions = [] if browse_directory else retrieval_candidates(
                    filtered_records, terms, domain=domain, fuzzy_matches=[row[2] for row in near_matches])
            if suggestions:
                result["suggestions"] = suggestions[:min(3, limit)]
                for suggestion in result["suggestions"]:
                    suggestion['contract'] = {
                        key: value for key, value in generation.search_records[suggestion['alias']].items()
                        if key not in INDEX_FIELDS
                    }
                    suggestion['contract']['score'] = suggestion['score']
            result["usage_hint"] = (
                "No exact match; this is not proof of unavailability. "
                "Check suggestions' contracts against the original task, including unmatched_terms. "
                "Invoke if a complete contract supports it; use man_tool only for missing information. "
                "Otherwise shorten the query, correct filters, or browse search_tools(domain=owner)."
            )
        if not hits and not result.get('suggestions') and domain and domain in available_domains and directory_records:
            # Navigation is independent of query matching. Only the visible,
            # explicitly selected bucket and all supplied filters are listed.
            # Directory entries do not establish support for the original task.
            directory_records.sort(key=lambda item: item["alias"])
            page = []
            for item in directory_records:
                purpose = str(item['purpose'])
                compact = {'alias': item['alias'], 'purpose': purpose}
                if len(purpose) > 160:
                    compact['purpose'] = purpose[:159].rstrip() + '…'
                    compact['purpose_truncated'] = True
                page.append(compact)
            result["directory"] = {
                "domain": domain, "tools": page, "total_count": len(directory_records),
            }
            result["usage_hint"] = (
                ("Domain directory requested. " if browse_directory else "No query match was returned. ") +
                "Entries are navigation, not matches. Use man_tool for a plausible alias's full contract, "
                "or query within this domain. Read omitted snapshot content with read_file. "
                "If unsuitable, choose another domain explicitly or report the task unresolved."
            )
        elif not hits and (not domain or domain not in available_domains):
            result["available_domains"] = sorted(available_domains - {""})
            result["usage_hint"] = (
                result.get("usage_hint", "") +
                " Choose a domain from available_domains and pass domain alone to browse its compact directory."
            ).strip()
        if result.get("usage_hint"):
            from pal.shared.tool_routing import TOOL_DISCOVERY_STOP_HINT
            result["usage_hint"] += " " + TOOL_DISCOVERY_STOP_HINT
        return result

    @staticmethod
    def _read_generation_tool(generation: ToolRegistryGeneration, alias: str) -> dict[str, Any] | None:
        if generation.catalog is not None:
            return generation.catalog.read_tool(alias.strip())
        record = generation.record_for_alias(alias)
        return tool_read_contract(record) if record is not None else None

    @staticmethod
    def _complete_builtin(
        record: CompiledToolRecord,
        output: dict[str, Any],
        *,
        llm_text: str = "",
        affordances: list[ToolAffordance] | None = None,
        context_delivery: dict[str, Any] | None = None,
    ) -> ToolInvocationResult:
        plan = record.result_rules.decide(record.execution, record.requires_effect_receipt, ResultFacts(ResultSource.BUILTIN))
        if plan.route is not ResultRoute.VALIDATE:
            raise RuntimeError("invalid built-in result plan")
        try:
            if record.output_model is None:
                raise TypeError("internal built-in has no OutputModel")
            validated = dump_output(validate_output(record.output_model, output))
        except (ValidationError, TypeError) as exc:
            outcome = plan.validation_failure_effect
            diagnostic = exception_reason(exc)
            return FailedResult(
                error_code="output_validation_failed",
                error=diagnostic,
                effect=outcome,
                retry=plan.failure_retry,
                llm_text=(f"Built-in output failed validation for {record.alias}.\n"
                          f"Validation error:\n{diagnostic}\n"
                          "Use man_tool with view=output to inspect the output contract.\n"
                          "Unvalidated tool result:\n" + render_structured_for_llm({
                              "output": diagnostic_value(output), "llm_text": diagnostic_text(llm_text, limit=None),
                          })),
                affordances=[ToolAffordance(tool="man_tool", arguments={"name": record.alias, "view": "output"},
                                           reason="Inspect the output contract to repair the provider; do not replay a mutation.")],
                recovery_hint="Repair the tool/provider output contract, not the task arguments. Do not repeat side effects to recover output.",
                details={"output_schema": record.output_schema, "raw_output": output, "raw_llm_text": llm_text},
            )
        return CompleteResult(
            output=validated,
            effect=plan.effect,
            llm_text=llm_text or render_structured_for_llm(validated),
            affordances=list(affordances or ()),
            context_delivery=(
                dict(context_delivery)
                if isinstance(context_delivery, dict)
                else None
            ),
        )

    def _call_record_sync(
        self,
        record: CompiledToolRecord,
        binding: BoundCapabilityAction,
        call: ToolCallIR,
        validated: BaseModel | dict[str, Any],
        turn_id: str | None,
        budget: ToolCallBudget | None,
        allow_tools: bool,
    ) -> Any:
        args = _invocation_args(validated)
        capability_call = CapabilityCall(
            name=record.canonical_path, args=args,
            meta=self._invocation_meta(call, turn_id=turn_id, budget=budget, allow_tools=allow_tools),
        )
        if self.runtime_root is not None and record.canonical_path in {
            "op_file_read", "op_file_write", "op_file_edit", "op_exec_shell",
        } and args.get("target") in {None, 0, "0", "local"}:
            from pal.foundation.managed_workspace_io import managed_workspace_sync_read_gate
            with managed_workspace_sync_read_gate(self.runtime_root):
                result = binding.callable(capability_call)
        else:
            result = binding.callable(capability_call)
        if inspect.isawaitable(result):
            raise RuntimeError(f"tool requires async execution: {record.alias}")
        return result

    async def _call_record_async(
        self,
        record: CompiledToolRecord,
        binding: BoundCapabilityAction,
        call: ToolCallIR,
        validated: BaseModel | dict[str, Any],
        turn_id: str | None,
        budget: ToolCallBudget | None,
        allow_tools: bool,
    ) -> Any:
        args = _invocation_args(validated)
        capability_call = CapabilityCall(
            name=record.canonical_path,
            args=args,
            meta=self._invocation_meta(call, turn_id=turn_id, budget=budget, allow_tools=allow_tools),
        )
        async def invoke() -> Any:
            if binding.async_callable is not None:
                result = binding.async_callable(capability_call)
                return await result if inspect.isawaitable(result) else result
            result = await self._call_sync_handler_async(binding, capability_call)
            return await result if inspect.isawaitable(result) else result

        if self.runtime_root is not None and record.canonical_path in {
            "op_file_read", "op_file_write", "op_file_edit", "op_exec_shell",
        } and args.get("target") in {None, 0, "0", "local"}:
            from pal.foundation.managed_workspace_io import managed_workspace_read_gate
            async with managed_workspace_read_gate(self.runtime_root):
                return await invoke()
        return await invoke()

    async def _call_sync_handler_async(
        self, binding: BoundCapabilityAction, call: CapabilityCall,
    ) -> Any:
        """Keep the caller's lifecycle fence until its worker actually exits."""
        owner = self.native_registry_owner
        if owner is not None and owner.worker_enabled:
            return await run_native_worker(owner, self.sync_executor, lambda: binding.callable(call),
                                           name=call.name, logger=_LOGGER)
        cancelled = threading.Event()

        def invoke() -> Any:
            # Cancellation must still prevent a queued call from starting.
            if not cancelled.is_set():
                return binding.callable(call)
            return None

        worker = asyncio.get_running_loop().run_in_executor(self.sync_executor, invoke)
        try:
            return await asyncio.shield(worker)
        except asyncio.CancelledError:
            cancelled.set()
            # Cancelling the waiter cannot stop an already-running thread.
            # Drain it under the outer lifecycle fence, including subsequent
            # cancellation requests, then propagate the original cancellation.
            while not worker.done():
                try:
                    await asyncio.shield(worker)
                except asyncio.CancelledError:
                    continue
                except BaseException:
                    break
            if not worker.cancelled():
                try:
                    result = worker.result()
                except BaseException as exc:
                    _LOGGER.warning(
                        "Synchronous capability %s failed while cancellation was pending:\n%s",
                        call.name, exception_report(exc),
                    )
                else:
                    if inspect.iscoroutine(result):
                        result.close()
            raise

    def _normalize_invocation_result(self, record, call, raw, *, budget, turn_id):
        # Normalization only: guidance resolution and the final model-text
        # budget happen once at the invoke-level finalizer, after every
        # override (including native appends) has contributed its fields.
        result = self._normalize_invocation_result_inner(record, call, raw, budget=budget, turn_id=turn_id)
        if not result.snapshot_refs and isinstance(raw, CapabilityResult) and raw.snapshot_refs:
            result = result.model_copy(update={"snapshot_refs": tuple(raw.snapshot_refs)})
        return result

    def deliver_invocation_result(
        self,
        record: CompiledToolRecord,
        call: ToolCallIR,
        raw: Any,
        *,
        budget: ToolCallBudget | None,
        turn_id: str | None,
    ) -> ToolInvocationResult:
        """Normalize and finalize one result for direct delivery paths.

        Background event and observation deliveries that bypass the invoke
        entry points still receive the same guidance resolution and final
        model-text budget as ordinary tool results (§9.2).
        """
        result = self._normalize_invocation_result(record, call, raw, budget=budget, turn_id=turn_id)
        return self._finalize_invocation_result(
            self.registry_generation, call, result, budget=budget, turn_id=turn_id
        )

    def _finalize_invocation_result(
        self,
        generation: ToolRegistryGeneration,
        call: ToolCallIR,
        result: ToolInvocationResult,
        *,
        budget: ToolCallBudget | None,
        turn_id: str | None,
    ) -> ToolInvocationResult:
        """Single authoritative exit for one logical tool result (§9.2-§9.3).

        Candidate guidance is resolved against the captured generation. Normal
        output is bounded separately from error presentation and metadata.
        Idempotent: an already-final result whose budgeted portion fits
        passes through unchanged, so nested
        wrappers (call_tool recursion, native overrides) never double-capture
        snapshots or stack fallbacks.
        """
        try:
            result = self._resolve_result_guidance(generation, result)
            if (isinstance(result, (FailedResult, RejectedResult))
                    and result.error_code != "invalid_arguments"
                    and not result.affordances and not result.recovery_hint):
                record = generation.record_for_alias(call.name)
                if record is not None and record.guidance.failure_next_steps.strip():
                    result = result.model_copy(update={"recovery_hint": record.guidance.failure_next_steps.strip()})
        except Exception as exc:
            # Guidance handling must never turn a delivered operation into a
            # new failure. Keep its recovery constraints and report this
            # additional fault without offering unvalidated actions.
            _LOGGER.warning("Unable to resolve tool result guidance:\n%s", exception_report(exc))
            updates = {
                "affordances": [],
                "llm_text": result.llm_text + "\nRecovery suggestions could not be validated; "
                    "operation status is unchanged:\n" + exception_reason(exc),
            }
            if isinstance(result, (FailedResult, RejectedResult)):
                updates["error"] = result.error + "\nRecovery guidance also failed: " + exception_reason(exc)
            else:
                updates.pop("llm_text")
                updates["output_error"] = (
                    (result.output_error + "\n" if result.output_error else "")
                    + "Recovery suggestions could not be validated; operation status is unchanged:\n"
                    + exception_reason(exc)
                )
            result = result.model_copy(update=updates)
        if isinstance(result, (FailedResult, RejectedResult)):
            # Redact the final failure projection, including provider output
            # rejected by validation. Preserve owner-authored errors and
            # receipts regardless of their length. Keep host evidence,
            # executable arguments, and successful business output unchanged.
            result = result.model_copy(update={
                "error": diagnostic_text(result.error, limit=None),
                "public_error": diagnostic_text(result.public_error, limit=None),
                "llm_text": diagnostic_text(result.llm_text, limit=None),
                "recovery_hint": diagnostic_text(result.recovery_hint, limit=None),
                "affordances": [action.model_copy(update={
                    "reason": diagnostic_text(action.reason, limit=None),
                }) for action in result.affordances],
            })
            if isinstance(result, FailedResult):
                result = result.model_copy(update={
                    "operation_result": diagnostic_text(result.operation_result, limit=None),
                    "effect_receipt": diagnostic_value(result.effect_receipt),
                })
            return result
        if result.output_error:
            result = result.model_copy(update={
                "output_error": diagnostic_text(result.output_error, limit=None),
            })
        return self._budget_invocation_result(result, call, budget=budget, turn_id=turn_id,
            output_rules=generation.result_rules.output_rules)

    def _present_output_contract_failure(self, result, call, *, turn_id, output_rules: OutputRulesPort | None = None):
        """Present Execution's own validation fault and retain rejected output.

        Only the output validator calls this. Provider-authored public errors
        and receipts must never pass through this diagnostic summarizer.
        """
        rules = output_rules or self.registry_generation.result_rules.output_rules
        text = result.llm_text
        if any(ref.coverage == "complete failure diagnostic" and text.endswith(snapshot_hint_variants(ref))
               for ref in result.snapshot_refs):
            return result
        if len(text) <= _DIAGNOSTIC_PREVIEW_CHARS and "Traceback (most recent call last):" not in text:
            return result
        summary = diagnostic_reason(text)
        heading = text.split("\n", 1)[0]
        if (heading and len(heading) < len(summary)
                and "Traceback (most recent call last):" not in heading and heading not in summary):
            summary = heading + "\n" + summary
        if len(summary) > _DIAGNOSTIC_PREVIEW_CHARS:
            try:
                summary = render_preview(summary, rules.head_tail(len(summary), _DIAGNOSTIC_PREVIEW_CHARS))
            except Exception as exc:
                return result.model_copy(update={"llm_text": text +
                    "\nDiagnostic preview unavailable: " + exception_reason(exc)})
        # Include recovery in the saved diagnostic as well as live metadata.
        try:
            full = diagnostic_text(text + self._rendered_guidance_tail(result, output_rules=rules), limit=None)
            lifetime = self.logical_context_for_turn(turn_id or call.call_id).execution_lifetime_id
            ref = self.result_snapshots.capture(full, call_id=call.call_id,
                lifetime=lifetime, coverage="complete failure diagnostic")
        except Exception as exc:
            # Service logging remains available when snapshot storage fails.
            return result.model_copy(update={"llm_text": summary +
                "\nDiagnostic snapshot unavailable: " + exception_reason(exc)})
        return result.model_copy(update={
            "llm_text": summary + "\n\nFull diagnostic:\n" + render_snapshot_hint(ref),
            "snapshot_refs": tuple(dict.fromkeys((*result.snapshot_refs, ref))),
        })

    def _resolve_result_guidance(
        self,
        generation: ToolRegistryGeneration,
        result: ToolInvocationResult,
    ) -> ToolInvocationResult:
        """Validate and dedup suggested actions against the captured view (§8)."""
        resolved: list[ToolAffordance] = []
        diagnostics: list[str] = []
        for candidate in normalize_affordances(result.affordances or (), limit=None):
            try:
                key = action_key(candidate)
                record = generation.record_for_alias(key.alias)
                if record is None or key.alias == "call_tool":
                    continue
                arguments = json.loads(key.arguments_json)
                validated = self._validate_invocation_input(record, arguments)
                if isinstance(validated, RejectedResult):
                    continue
                if isinstance(self._resolve_record_binding(generation, record, validated), RejectedResult):
                    continue
                if key.alias == "man_tool" and generation.record_for_alias(arguments["name"]) is None:
                    continue
                if key.alias in generation.direct_aliases:
                    action = ToolAffordance(tool=key.alias, arguments=arguments, reason=candidate.reason)
                else:
                    wrapper = generation.direct_aliases.get("call_tool")
                    if wrapper is None:
                        continue
                    arguments = {"name": key.alias, "args": arguments}
                    if isinstance(self._validate_invocation_input(wrapper, arguments), RejectedResult):
                        continue
                    action = ToolAffordance(tool="call_tool", arguments=arguments, reason=candidate.reason)
                resolved.append(action)
            except Exception as exc:
                _LOGGER.warning("Dropping invalid tool result affordance:\n%s", exception_report(exc))
                diagnostics.append(exception_reason(exc))
        resolved = normalize_affordances(resolved)
        if resolved == list(result.affordances or ()) and not diagnostics:
            return result
        updates = {"affordances": resolved}
        if diagnostics:
            updates["llm_text"] = result.llm_text + "\nSome recovery suggestions could not be validated:\n" + "\n".join(diagnostics)
            if isinstance(result, (FailedResult, RejectedResult)):
                updates["error"] = result.error + "\nRecovery guidance also failed: " + diagnostic_summary("\n".join(diagnostics))
            else:
                updates.pop("llm_text")
                updates["output_error"] = (
                    (result.output_error + "\n" if result.output_error else "")
                    + "Some recovery suggestions could not be validated:\n" + "\n".join(diagnostics)
                )
        return result.model_copy(update=updates)

    def _budget_invocation_result(self, result, call, *, budget, turn_id, output_rules: OutputRulesPort | None = None):
        """Bound normal output independently of status and recovery metadata.

        Affordances are validated and capped separately. They are appended
        outside this budget so suggestions cannot crowd out operation facts.
        """
        limit = self._resolve_char_limit(budget) if budget else None
        if limit is None:
            return result
        text = result.llm_text
        if len(text) <= limit:
            return result
        refs = tuple(result.snapshot_refs or ())
        delivery = getattr(result, "context_delivery", None)
        manifest = FileDeliveryManifest.from_dict(delivery) if delivery else None
        managed_snapshot = bool(
            isinstance(result, CompleteResult)
            and call.name == "read_file"
            and type(call.args.get("target", 0)) is int
            and call.args.get("target", 0) == 0
            and not (manifest and manifest.remote)
            and call.args.get("file_path")
            and self.result_snapshots is not None
            and self.result_snapshots.lookup_path(str(call.args["file_path"])) is not None
        )
        long_line = bool(manifest) and manifest.operation == "read" and any(
            span.line_length > limit for span in manifest.spans
        )
        if long_line and not managed_snapshot:
            extra = (
                "\nA source line exceeds this delivery budget. Use run_shell with awk/sed/wc "
                "to inspect bounded portions of the original file. edit_file requires complete "
                "source lines; for this case use a focused shell edit (for example sed), checking "
                "the current source before modifying it. Reading the output copy grants no source edit authority."
            )
        elif long_line and managed_snapshot:
            extra = (
                "\nA line of this result snapshot exceeds the delivery budget. View bounded "
                "fragments (for example head/tail portions) instead of whole lines; snapshots "
                "are immutable evidence, not editable sources."
            )
        else:
            extra = ""
        try:
            lifetime = self.logical_context_for_turn(turn_id or call.call_id).execution_lifetime_id
            existing = self.result_snapshots.lookup_path(call.args["file_path"]) if call.args.get("file_path") else None
            # A component attachment is not evidence of complete result coverage.
            # Reads of managed snapshots keep their original source reference;
            # other results must preserve the exact pre-budget result body.
            matching = None
            if refs and not managed_snapshot:
                encoded = text.encode("utf-8")
                digest = hashlib.sha256(encoded).hexdigest()
                matching = next((item for item in refs if item.digest == digest
                                 and item.size_bytes == len(encoded)), None)
                del encoded
            # Snapshot reads intentionally omit source-edit delivery authority;
            # their original reference remains valid without a manifest.
            ref = existing if managed_snapshot else matching
            if ref is None:
                ref = self.result_snapshots.capture(text, call_id=call.call_id,
                    lifetime=lifetime, coverage="complete result text")
            refs = tuple(dict.fromkeys((*refs, ref)))
            hint = render_snapshot_hint(ref) + extra
        except Exception as exc:
            # Never destroy the only copy of a result, including a successful
            # mutation's evidence. Appending leaves file-delivery offsets and
            # existing snapshot references intact.
            updates = {
                "llm_text": text + "\n\nComplete output could not be saved:\n" + exception_reason(exc)
                    + "\nThe full result is shown above beyond the output budget because no complete snapshot "
                      "could be saved. Operation status is unchanged; do not repeat side effects to recover output.",
            }
            if isinstance(result, CompleteResult):
                updates["output_error"] = result.output_error or diagnostic_text(str(exc), limit=None)
            return result.model_copy(update=updates)
        rules = output_rules or self.registry_generation.result_rules.output_rules
        try:
            # All counts passed to native are bounded by actual Python text
            # lengths. Negative/arbitrarily large preview preferences retain
            # the same saturating compatibility semantics.
            cap = max(0, min(int(budget.preview_chars or 1000), limit))
            plan = rules.spill(len(text), limit, cap, len(hint),
                manifest.spans if manifest and isinstance(result, CompleteResult) else ())
            fact_block = _leading_fact_block(text) if plan.preview.kind is PreviewKind.PREFIX_OR_FACT else None
            preview = render_preview(text, plan.preview, fact_block=fact_block)
        except Exception as exc:
            # The full snapshot already exists. Explicitly retain the full
            # result rather than silently falling back to a portable reducer.
            reason = exception_reason(exc)
            updates = {"llm_text": text + "\n\nOutput preview unavailable: " + reason + "\n" + hint,
                       "snapshot_refs": refs}
            if isinstance(result, CompleteResult):
                updates["replay_result_ref"] = result.replay_result_ref or call.call_id
                updates["output_error"] = (result.output_error + "\n" if result.output_error else "") + reason
                if manifest:
                    updates["context_delivery"] = None
            return result.model_copy(update=updates)
        # Status and recovery metadata are outside the normal-output
        # budget; delivery proof is exactly the owner's projected spans.
        updates = {"llm_text": preview + "\n\n" + hint, "snapshot_refs": refs}
        if isinstance(result, CompleteResult):
            updates["replay_result_ref"] = result.replay_result_ref or (call.call_id if refs else "")
            if manifest:
                updates["context_delivery"] = replace(manifest, spans=plan.spans, complete_file=False,
                    inherited_ranges=(), parent_result_ids=(), empty_file=False).to_dict()
            if plan.proof is not OutputCode.OK:
                reason = f"File delivery proof refused: {plan.proof.name.lower()}"
                updates["output_error"] = (result.output_error + "\n" if result.output_error else "") + reason
        return result.model_copy(update=updates)

    def _normalize_invocation_result_inner(
        self,
        record: CompiledToolRecord,
        call: ToolCallIR,
        raw: Any,
        *,
        budget: ToolCallBudget | None,
        turn_id: str | None,
    ) -> ToolInvocationResult:
        if isinstance(raw, (RejectedResult, FailedResult)):
            return raw
        if isinstance(raw, CompleteResult):
            plan = record.result_rules.decide(record.execution, record.requires_effect_receipt,
                ResultFacts(ResultSource.PREVALIDATED_COMPLETE, raw.effect))
            if plan.route is not ResultRoute.PREVALIDATED:
                raise RuntimeError("invalid prevalidated result plan")
            return raw.model_copy(update={"report_effect": True}) if plan.report_effect and not raw.report_effect else raw
        receipt: EffectReceipt | None = None
        affordances: list[ToolAffordance] = []
        recovery_hint = ""
        llm_text = ""
        context_delivery: dict[str, Any] | None = None
        context_messages: tuple[ToolContextMessageIR, ...] = ()
        from pal.execution.activity import capture_activity_output
        capture_activity_output(record.alias, raw, background_execution=bool(record.binding.descriptor.metadata.get("background_execution")))
        if isinstance(raw, ToolHandlerResult):
            candidate = raw.output
            receipt = raw.effect_receipt
            affordances = normalize_affordances(raw.affordances, limit=None)
            recovery_hint = str(raw.recovery_hint or "")
            llm_text = raw.llm_text
        elif isinstance(raw, CapabilityResult):
            llm_text = str(raw.llm_text or "")
            raw_status = raw.status
            raw_structured = raw.structured
            raw_text = str(raw.text or "")
            raw_receipt = raw.effect_receipt
            raw_delivery = raw.context_delivery
            if isinstance(raw_delivery, dict):
                context_delivery = dict(raw_delivery)
            context_messages = tuple(raw.context_messages or ())
            affordances = normalize_affordances(raw.affordances or (), limit=None)
            recovery_hint = str(raw.recovery_hint or "")
            if isinstance(raw_receipt, EffectReceipt):
                receipt = raw_receipt
            if raw_status != RuntimeStatus.OK:
                # Pick the best failure guidance instead of stacking every
                # source (§6.1): handler-provided recovery wins; the declared
                # fallback fills the recovery hint only when nothing more
                # specific exists.
                recovery_hint, owner_affordances = self._safe_failure_guidance(
                    handler_recovery_hint=str(raw.recovery_hint or ""),
                    handler_affordances=affordances,
                    declared_failure_next_steps=record.guidance.failure_next_steps.strip(),
                )
                declared_retry = (raw_structured or {}).get("retry")
                explicit_retry = (RetryDirective(declared_retry) if isinstance(declared_retry, str)
                                  and declared_retry in {item.value for item in RetryDirective} else None)
                plan = record.result_rules.decide(record.execution, record.requires_effect_receipt, ResultFacts(
                    ResultSource.OWNER_FAILURE, receipt.outcome if receipt is not None else None,
                    (raw_structured or {}).get("kind") == "rejected", explicit_retry,
                ))
                if plan.route not in {ResultRoute.REJECTED, ResultRoute.FAILED}:
                    raise RuntimeError("invalid owner failure result plan")
                outcome, retry = plan.effect, plan.failure_retry
                result_type = RejectedResult if plan.route is ResultRoute.REJECTED else FailedResult
                declared_error = (raw_structured or {}).get("error")
                if isinstance(declared_error, str) and declared_error.strip():
                    error = diagnostic_summary(declared_error)
                elif isinstance(declared_error, (dict, list)) and declared_error:
                    error = render_structured_for_llm(diagnostic_value(declared_error, summarize=True))
                else:
                    error = raw_text or llm_text
                return result_type(
                    error_code=str((raw_structured or {}).get("error_code") or raw_status or "handler_failed"),
                    error=error,
                    effect=outcome,
                    retry=retry,
                    llm_text=llm_text or raw_text or error,
                    affordances=owner_affordances,
                    recovery_hint=recovery_hint,
                    details=dict(raw_structured or {}),
                    public_error=raw.public_error, public_returncode=raw.public_returncode,
                    snapshot_refs=raw.snapshot_refs,
                    context_messages=context_messages,
                )
            candidate = raw_structured if raw_structured is not None else {"text": raw_text}
            # Only tools/call uses structuredContent. A prompts/get result
            # already has its normalized messages and read effect receipt.
            if (record.is_mcp and record.binding.descriptor.metadata["mcp"]["kind"] == "tool"
                    and isinstance(candidate, dict) and isinstance(candidate.get("raw_result"), dict)):
                mcp_raw = dict(candidate["raw_result"])
                candidate = mcp_raw.get("structuredContent") if record.output_schema != McpToolOutput.model_json_schema(mode="validation") else {
                    "content": list(mcp_raw.get("content") or []),
                    "structured_content": mcp_raw.get("structuredContent"),
                    "is_error": bool(mcp_raw.get("isError")),
                }
                receipt = EffectReceipt(outcome=EffectOutcome.APPLIED, receipt={"mcp_response": True})
        else:
            candidate = raw

        plan = record.result_rules.decide(record.execution, record.requires_effect_receipt,
            ResultFacts(ResultSource.RETURNED, receipt.outcome if receipt is not None else None))
        if plan.route is ResultRoute.MISSING_RECEIPT:
            outcome = plan.effect
            return FailedResult(
                error_code="missing_effect_receipt",
                error=f"effectful handler for {record.alias} returned no effect receipt",
                effect=outcome,
                retry=plan.failure_retry,
                llm_text=(f"Effect outcome is unknown for {record.alias}; the handler returned no effect receipt. "
                          "Reconcile before retrying.\nUnvalidated tool result:\n" + render_structured_for_llm({
                              "output": diagnostic_value(candidate), "llm_text": diagnostic_text(llm_text, limit=None),
                          })),
                details={"raw_output_text": render_structured_for_llm(candidate), "raw_llm_text": llm_text},
                snapshot_refs=raw.snapshot_refs if isinstance(raw, CapabilityResult) else (),
                recovery_hint=recovery_hint,
                affordances=affordances,
                context_messages=context_messages,
            )
        if plan.route is not ResultRoute.VALIDATE:
            raise RuntimeError("invalid handler return result plan")

        try:
            if record.is_mcp:
                Draft202012Validator(record.output_schema).validate(candidate)
                output: Any = candidate
            else:
                if record.output_model is None:
                    raise TypeError("internal tool has no OutputModel")
                output_model = validate_output(record.output_model, candidate)
                output = dump_output(output_model)
        except (ValidationError, JsonSchemaValidationError, TypeError) as exc:
            outcome = plan.validation_failure_effect
            diagnostic = exception_report(exc)
            return self._present_output_contract_failure(FailedResult(
                error_code="output_validation_failed",
                error=exception_summary(exc),
                effect=outcome,
                retry=plan.failure_retry,
                llm_text=(f"Tool output contract error for {record.alias}; effect={outcome.value}.\n"
                          f"Validation error:\n{diagnostic}\n"
                          "This is a tool/provider output error, not a task argument error. "
                          "Inspect the captured result and repair the tool/provider contract; "
                          "do not repeat side effects to retrieve this output.\n"
                          "Unvalidated tool result:\n" + render_structured_for_llm({
                              "output": diagnostic_value(candidate), "llm_text": diagnostic_text(llm_text, limit=None),
                          })),
                details={"output_schema": record.output_schema,
                         "raw_output_text": render_structured_for_llm(candidate),
                         "raw_llm_text": llm_text},
                recovery_hint=(recovery_hint + "\n" if recovery_hint else "") +
                    "Repair the tool/provider output contract, not the task arguments. Do not repeat side effects to recover output.",
                affordances=affordances,
                operation_result=diagnostic_text(llm_text, limit=None),
                effect_receipt=diagnostic_value(receipt.receipt) if receipt is not None else {},
                context_messages=context_messages,
            ), call, turn_id=turn_id, output_rules=record.result_rules.output_rules)
        # Handler text is data, including leading/trailing whitespace. Only
        # Pal-owned structured serialization may change presentation.
        rendered = llm_text or render_structured_for_llm(output)
        refs = raw.snapshot_refs if isinstance(raw, CapabilityResult) else ()
        return CompleteResult(
            output=output, effect=plan.effect, llm_text=rendered, report_effect=plan.report_effect,
            affordances=affordances, recovery_hint=recovery_hint, context_delivery=context_delivery,
            snapshot_refs=refs, replay_result_ref=call.call_id if refs else "", context_messages=context_messages,
        )

    def bind_result_history(self, memory_service) -> None:
        if memory_service is not None:
            self.result_snapshots.bind_history(memory_service.history)

    def unbind_result_history(self, memory_service) -> None:
        if memory_service is not None:
            self.result_snapshots.unbind_history(memory_service.history)

    def fork_transient(self) -> ExecutionRuntime:
        """Borrow capabilities/extension services with isolated, non-durable tool state.

        The child does not own the shared executor, extension or snapshot store;
        it must release its history references, not shut down those services.
        """
        from copy import copy

        child = copy(self)
        child.transient = True
        child.logical_state = self.logical_state.new_isolated()
        child.execution_sessions = LogicalExecutionSessions(state_backend=child.logical_state)
        child._interrupt_handles = {}
        child._interrupt_tasks = {}
        child._interrupt_state_lock = threading.Lock()
        return child

    async def finish_transient_turn(self, turn_id: str) -> None:
        """Drain this temporary owner's work without shutting down shared services."""
        await self.interrupt_turn(turn_id)
        self.execution_sessions.clear_visible_results(turn_id)

    def configure_runtime_root(self, root) -> None:
        root = Path(root)
        if self.result_snapshots.references():
            raise RuntimeError("Cannot move runtime storage while output snapshots are live")
        candidate = self.snapshot_store_factory(root)
        try:
            self.result_snapshots.close()
        except BaseException:
            candidate.close()
            raise
        self.runtime_root = root
        self.result_snapshots = candidate


    @staticmethod
    def _rejected_error_result(exc: ToolRejectedError) -> RejectedResult:
        text = exception_reason(exc)
        return rejection(
            exc.error_code,
            text,
            retry=exc.retry,
            affordances=normalize_affordances(exc.affordances, limit=None),
            details=dict(exc.details),
            recovery_hint=str(getattr(exc, "recovery_hint", "") or ""),
        )

    @staticmethod
    def _safe_failure_guidance(
        *,
        handler_recovery_hint: str,
        handler_affordances: list[ToolAffordance],
        declared_failure_next_steps: str,
    ) -> tuple[str, list[ToolAffordance]]:
        try:
            return resolve_failure_guidance(
                handler_recovery_hint=handler_recovery_hint,
                handler_affordances=handler_affordances,
                declared_failure_next_steps=declared_failure_next_steps,
            )
        except Exception as exc:
            _LOGGER.warning("Unable to resolve failure guidance; retaining operation failure:\n%s", exception_report(exc))
            hint = handler_recovery_hint or declared_failure_next_steps
            return hint, []

    @staticmethod
    def _handler_exception_result(record: CompiledToolRecord, exc: Exception) -> FailedResult:
        receipt = getattr(exc, "effect_receipt", None)
        explicit_retry = exc.retry if isinstance(exc, ToolExecutionError) else None
        plan = record.result_rules.decide(record.execution, record.requires_effect_receipt, ResultFacts(
            ResultSource.HANDLER_ERROR, receipt.outcome if isinstance(receipt, EffectReceipt) else None,
            explicit_retry=explicit_retry if isinstance(explicit_retry, RetryDirective) else None,
        ))
        if plan.route is not ResultRoute.FAILED:
            raise RuntimeError("invalid handler error result plan")
        outcome, retry = plan.effect, plan.failure_retry
        diagnostic = exception_reason(exc)
        details = dict(getattr(exc, "details", {}) or {})
        llm_text = f"{record.alias}: {diagnostic}"
        recovery_hint, affordances = ExecutionRuntime._safe_failure_guidance(
            handler_recovery_hint=str(getattr(exc, "recovery_hint", "") or ""),
            handler_affordances=list(getattr(exc, "affordances", ()) or ()),
            declared_failure_next_steps=record.guidance.failure_next_steps.strip(),
        )
        return FailedResult(
            error_code=str(getattr(exc, "error_code", "handler_exception") or "handler_exception"),
            error=diagnostic,
            effect=outcome,
            retry=retry,
            llm_text=llm_text,
            affordances=affordances,
            recovery_hint=recovery_hint,
            details=details,
        )

    @classmethod
    def _canonical_result_from_invocation(
        cls,
        alias: str,
        call_id: str | None,
        result: ToolInvocationResult,
        *,
        output_rules: OutputRulesPort = PYTHON_OUTPUT_RULES,
    ) -> ToolExecutionResult:
        rendered = cls._render_invocation_for_llm(result, output_rules=output_rules)
        if isinstance(result, CompleteResult):
            structured = result.output if isinstance(result.output, dict) else {"output": result.output}
            return ToolExecutionResult(
                name=alias,
                ok=True,
                text=rendered,
                structured=structured,
                call_id=call_id,
                llm_text=rendered,
                status=RuntimeStatus.OK,
                invocation_result=result,
                context_delivery=(
                    dict(result.context_delivery)
                    if isinstance(result.context_delivery, dict)
                    else None
                ),
                replay_result_ref=str(result.replay_result_ref or ""),
                snapshot_refs=result.snapshot_refs,
                context_messages=tuple(result.context_messages),
            )
        return ToolExecutionResult(name=alias, ok=False, text=rendered,
            structured=result.model_dump(mode="json"), call_id=call_id,
            llm_text=rendered, status=result.error_code, invocation_result=result,
            snapshot_refs=result.snapshot_refs, replay_result_ref=call_id if result.snapshot_refs else "",
            context_messages=tuple(result.context_messages))

    @staticmethod
    def _invocation_metadata_values(
        result: ToolInvocationResult,
        *,
        recovery_hint: str | None = None,
        affordances: list[ToolAffordance] | None = None,
        output_rules: OutputRulesPort = PYTHON_OUTPUT_RULES,
    ) -> dict[str, Any]:
        hint = (str(result.recovery_hint or "") if recovery_hint is None else recovery_hint).strip()
        actions = result.affordances if affordances is None else affordances
        complete = isinstance(result, CompleteResult)
        failed = isinstance(result, FailedResult)
        fields = output_rules.metadata(PresentationFacts(
            PresentationKind.COMPLETE if complete else (PresentationKind.FAILED if failed else PresentationKind.REJECTED),
            result.effect,
            report_effect=bool(result.report_effect) if complete else False,
            delivery_error=bool(result.output_error) if complete else False,
            recovery=bool(hint), affordances=bool(actions),
            operation_result=bool(result.operation_result) if failed else False,
            effect_receipt=bool(result.effect_receipt) if failed else False,
        ))
        metadata: dict[str, Any] = {}
        if fields & MetadataField.FAILURE_CORE:
            if not isinstance(result, (RejectedResult, FailedResult)):
                raise RuntimeError("failure metadata plan for complete result")
            metadata.update({"kind": result.kind, "effect": result.effect.value,
                             "error_code": result.error_code, "retry": result.retry.value})
            # Public failure reasons are never normal-output budget. Avoid
            # duplicating the body when it already contains the exact cause.
            if result.public_error and result.public_error not in result.llm_text:
                metadata["error"] = result.public_error
            # The owner must explicitly publish the scalar process fact.
            if result.public_returncode is not None:
                metadata["returncode"] = result.public_returncode
        if fields & MetadataField.OPERATION_RESULT:
            if not failed:
                raise RuntimeError("operation result metadata without failed result")
            metadata["operation_result"] = result.operation_result
        if fields & MetadataField.EFFECT_RECEIPT:
            if not failed:
                raise RuntimeError("effect receipt metadata without failed result")
            metadata["effect_receipt"] = result.effect_receipt
        if fields & MetadataField.EFFECT:
            metadata["effect"] = result.effect.value
        if fields & MetadataField.DELIVERY_ERROR:
            if not complete:
                raise RuntimeError("delivery error metadata without complete result")
            metadata["delivery_error"] = result.output_error
        if fields & MetadataField.RECOVERY:
            metadata["recovery"] = hint
        if fields & MetadataField.AFFORDANCES:
            metadata["affordances"] = [item.model_dump(mode="json") for item in actions]
        return metadata

    @classmethod
    def _rendered_guidance_tail(
        cls, result: ToolInvocationResult, *, include_affordances: bool = True,
        output_rules: OutputRulesPort = PYTHON_OUTPUT_RULES,
    ) -> str:
        """The deterministic metadata suffix the renderer appends to the body."""
        metadata = cls._invocation_metadata_values(
            result, affordances=None if include_affordances else [], output_rules=output_rules,
        )
        if not metadata:
            return ""
        return f"\n\nTool result metadata: {render_structured_for_llm(metadata)}"

    @classmethod
    def _render_invocation_for_llm(cls, result: ToolInvocationResult, *,
                                   output_rules: OutputRulesPort = PYTHON_OUTPUT_RULES) -> str:
        base = str(result.llm_text or "")
        return base + cls._rendered_guidance_tail(result, output_rules=output_rules)

    def execute_tool(
        self,
        call: ToolCallIR,
        *,
        allow_tools: bool = True,
        budget: ToolCallBudget | None = None,
        turn_id: str | None = None,
    ) -> ToolExecutionResult:
        captured = self.registry_generation
        invocation = self.invoke_model_tool(
            call,
            allow_tools=allow_tools,
            budget=budget,
            turn_id=turn_id,
            generation=captured,
        )
        return self._canonical_result_from_invocation(call.name, getattr(call, "call_id", None), invocation,
            output_rules=captured.result_rules.output_rules)

    async def execute_tool_async(
        self,
        call: ToolCallIR,
        *,
        allow_tools: bool = True,
        budget: ToolCallBudget | None = None,
        turn_id: str | None = None,
    ) -> ToolExecutionResult:
        if self.activity_decorator is not None:
            return await self.activity_decorator.invoke(
                call,
                lambda: self._execute_tool_async(call, allow_tools=allow_tools, budget=budget, turn_id=turn_id),
                turn_id=turn_id,
            )
        return await self._execute_tool_async(call, allow_tools=allow_tools, budget=budget, turn_id=turn_id)

    async def _execute_tool_async(
        self,
        call: ToolCallIR,
        *,
        allow_tools: bool = True,
        budget: ToolCallBudget | None = None,
        turn_id: str | None = None,
    ) -> ToolExecutionResult:
        captured = self.registry_generation
        invocation = await self.invoke_model_tool_async(
            call,
            allow_tools=allow_tools,
            budget=budget,
            turn_id=turn_id,
            generation=captured,
        )
        return self._canonical_result_from_invocation(call.name, getattr(call, "call_id", None), invocation,
            output_rules=captured.result_rules.output_rules)

    def _invocation_meta(
        self,
        call: ToolCallIR,
        *,
        turn_id: str | None,
        budget: ToolCallBudget | None,
        allow_tools: bool,
    ) -> dict[str, Any]:
        return {
            "turn_id": str(turn_id or ""),
            "tool_call": call,
            "budget": budget,
            "allow_tools": bool(allow_tools),
            "execution_runtime": self,
            **({"transient_execution": True} if self.transient else {}),
        }

    def _resolve_char_limit(self, budget: ToolCallBudget) -> int | None:
        candidates = [value for value in (budget.max_output_chars, budget.max_stdout_chars) if isinstance(value, int) and value > 0]
        if not candidates:
            return None
        return min(candidates)

    def _invocation_gate(self, semantics, *, asynchronous: bool = False):
        access = semantics.lifecycle_access
        if access is LifecycleAccess.OWNER_MANAGED:
            return contextlib.nullcontext()
        if access is LifecycleAccess.EXCLUSIVE:
            return self.lifecycle_gate.write_async() if asynchronous else self.lifecycle_gate.write()
        return self.lifecycle_gate.read_async() if asynchronous else self.lifecycle_gate.read()

    @staticmethod
    def _native_binding_mode(semantics) -> GateMode | None:
        if semantics.lifecycle_access is LifecycleAccess.OWNER_MANAGED:
            return None
        return GateMode.EXCLUSIVE if semantics.lifecycle_access is LifecycleAccess.EXCLUSIVE else GateMode.SHARED

    @contextlib.contextmanager
    def _binding_gate_sync(self, semantics, admission: BindingAdmissionPort):
        owner = self.native_registry_owner
        if owner is not None:
            if not isinstance(admission, NativeMountAdmission):
                raise NativeGateError("binding admission type", GateCode.WRONG_MOUNT)
            with owner.binding_sync(self._native_binding_mode(semantics), admission) as admitted:
                yield admitted
            return
        with self._invocation_gate(semantics):
            with self._registry_lock:
                admitted = admission.live
            yield admitted

    @contextlib.asynccontextmanager
    async def _binding_gate_async(self, semantics, admission: BindingAdmissionPort):
        owner = self.native_registry_owner
        if owner is not None:
            if not isinstance(admission, NativeMountAdmission):
                raise NativeGateError("binding admission type", GateCode.WRONG_MOUNT)
            async with owner.binding_async(self._native_binding_mode(semantics), admission) as admitted:
                yield admitted
            return
        async with self._invocation_gate(semantics, asynchronous=True):
            with self._registry_lock:
                admitted = admission.live
            yield admitted

    def _registered_invocation(self, call: CapabilityCall) -> tuple[CapabilityCall, BoundCapabilityAction | CapabilityResult]:
        with self._registry_lock:
            generation = self.registry_generation
            canonical = generation.capability_index.canonical_path_for(call.name)
            captured = CapabilityCall(name=canonical, args=dict(call.args), meta=dict(call.meta))
            return captured, self._resolve_binding(captured, generation=generation)

    @staticmethod
    def _registered_admission_error(call: CapabilityCall) -> CapabilityResult:
        return CapabilityResult(status=RuntimeStatus.ERROR, text=f"unknown capability: {call.name}",
                                llm_text=f"unknown capability: {call.name}")

    def call_registered(self, call: CapabilityCall) -> CapabilityResult:
        call, bound = self._registered_invocation(call)
        if isinstance(bound, CapabilityResult):
            return bound
        with self._binding_gate_sync(bound.descriptor.execution, bound.admission) as admitted:
            if not admitted:
                return self._registered_admission_error(call)
            result = bound.callable(call)
            if inspect.isawaitable(result):
                raise RuntimeError(f"capability requires async execution: {call.name}")
            return result

    async def call_registered_async(self, call: CapabilityCall) -> CapabilityResult:
        call, bound = self._registered_invocation(call)
        if isinstance(bound, CapabilityResult):
            return bound
        async with self._binding_gate_async(bound.descriptor.execution, bound.admission) as admitted:
            if not admitted:
                return self._registered_admission_error(call)
            if bound.async_callable is not None:
                result = bound.async_callable(call)
                return await result if inspect.isawaitable(result) else result
            result = await self._call_sync_handler_async(bound, call)
            return await result if inspect.isawaitable(result) else result

    def _resolve_binding(
        self,
        call: CapabilityCall,
        *,
        generation: ToolRegistryGeneration | None = None,
    ) -> BoundCapabilityAction | CapabilityResult:
        captured = generation or self.registry_generation
        singleton = captured.canonical_bindings.get(call.name, SINGLETON_TARGET)
        if singleton is not None:
            return singleton

        target_id = str(call.args.get("target_id") or "").strip()
        if not target_id:
            for descriptor_name in captured.capability_index.by_canonical.get(call.name, ()):
                descriptor = captured.capability_index.records.get(descriptor_name)
                if descriptor is None:
                    continue
                target_argument = str(descriptor.metadata.get("target_argument") or "")
                if target_argument:
                    target_id = str(call.args.get(target_argument) or "").strip()
                    if target_id:
                        break
        target_id = target_id or SINGLETON_TARGET
        bound = captured.canonical_bindings.get(call.name, target_id)
        if bound is not None:
            return bound
        matching = captured.capability_index.by_canonical.get(call.name, [])
        if matching and target_id == SINGLETON_TARGET:
            descriptors = [captured.capability_index.records[record_id] for record_id in matching]
            target_argument = next(
                (
                    str(descriptor.metadata.get("target_argument") or "")
                    for descriptor in descriptors
                    if descriptor.metadata.get("target_argument")
                ),
                "target_id",
            )
            instance_targets = list(captured.dispatch.targets(call.name))
            if instance_targets:
                return _target_name_required_result(
                    canonical_path=call.name,
                    argument=target_argument,
                    available_names=instance_targets,
                )
        return CapabilityResult(
            status=RuntimeStatus.ERROR,
            text=f"unknown capability: {call.name}",
            llm_text=f"unknown capability: {call.name}",
        )

    def _resolve_descriptor(self, name: str) -> CapabilityDescriptor | CapabilityResult | None:
        candidates: list[CapabilityDescriptor] = []
        raw = str(name or "").strip()
        direct = self.compiled_capability_index.records.get(raw)
        if direct is not None:
            return direct
        canonical_path = self.resolve_capability_address(raw)
        candidates.extend(
            self.compiled_capability_index.records[record_id]
            for record_id in self.compiled_capability_index.by_canonical.get(canonical_path, [])
            if record_id in self.compiled_capability_index.records
        )
        if not candidates:
            return None
        unique: dict[str, CapabilityDescriptor] = {descriptor.name: descriptor for descriptor in candidates}
        candidates = list(unique.values())
        singleton = [descriptor for descriptor in candidates if (descriptor.target_id or SINGLETON_TARGET) == SINGLETON_TARGET]
        if len(singleton) == 1:
            return singleton[0]
        if len(singleton) > 1:
            return CapabilityResult(
                status=RuntimeStatus.INVALID,
                text="capability alias is ambiguous",
                structured={"name": name, "matches": [item.name for item in singleton]},
                llm_text="capability alias is ambiguous",
            )
        instance_targets = sorted(
            {
                descriptor.target_id
                for descriptor in candidates
                if descriptor.target_id and descriptor.target_id != SINGLETON_TARGET
            }
        )
        if instance_targets:
            return _target_name_required_result(name=name, argument="target_id", available_names=instance_targets)
        return None

    def resolve_capability_address(self, name: object) -> str:
        return self.compiled_capability_index.canonical_path_for(str(name or "").strip())

    def project_llm_text(self, value: object) -> str:
        generation = self.registry_generation
        return generation.project_llm_text(value)

    def execute(self, call: CapabilityCall) -> CapabilityResult:
        try:
            return self.call_registered(
                CapabilityCall(
                    name=call.name,
                    args=dict(call.args),
                    meta={**dict(call.meta), "execution_runtime": self},
                )
            )
        except Exception as exc:
            return self._capability_exception_result(call, exc)

    async def execute_async(self, call: CapabilityCall) -> CapabilityResult:
        try:
            return await self.call_registered_async(
                CapabilityCall(
                    name=call.name,
                    args=dict(call.args),
                    meta={**dict(call.meta), "execution_runtime": self},
                )
            )
        except Exception as exc:
            return self._capability_exception_result(call, exc)

    def tool_call_failed_result(self, call: ToolCallIR, exc: Exception) -> ToolExecutionResult:
        """Execution owns the fallback when no provider result was delivered."""
        reason = exception_reason(exc)
        result = FailedResult(
            error_code="tool_timeout" if isinstance(exc, TimeoutError) else "tool_rpc_failed",
            error=reason, llm_text=f"{call.name}: {reason}",
            effect=EffectOutcome.UNKNOWN, retry=RetryDirective.RECONCILE_FIRST,
            recovery_hint="Inspect the operation state before retrying; no result was received.",
        )
        return self._canonical_result_from_invocation(call.name, call.call_id, result,
            output_rules=self.registry_generation.result_rules.output_rules)

    @staticmethod
    def _capability_exception_result(call: CapabilityCall, exc: Exception) -> CapabilityResult:
        rejected = isinstance(exc, ToolRejectedError)
        declared = isinstance(exc, (ToolRejectedError, ToolExecutionError))
        diagnostic = exception_reason(exc)
        text = diagnostic if rejected else f"Capability execution failed: {diagnostic}"
        details = dict(exc.details) if declared else {}
        structured = {
            **details,
            "kind": "rejected" if rejected else "failed",
            "error_code": exc.error_code if declared else "handler_exception",
            "capability": call.name,
        }
        if "error" in structured:
            structured["diagnostic"] = diagnostic
        else:
            structured["error"] = diagnostic
        retry = exc.retry if declared else None
        if isinstance(retry, RetryDirective):
            structured["retry"] = retry.value
        return CapabilityResult(
            status=RuntimeStatus.INVALID if rejected else RuntimeStatus.ERROR,
            text=text, llm_text=text, structured=structured,
            effect_receipt=(EffectReceipt(outcome=EffectOutcome.NOT_STARTED) if rejected else
                            exc.effect_receipt if isinstance(exc, ToolExecutionError) else None),
            recovery_hint=exc.recovery_hint if declared else "",
            affordances=tuple(exc.affordances) if declared else (),
        )

    async def interrupt_turn(self, turn_id: str) -> None:
        if not turn_id:
            return
        with self._interrupt_state_lock:
            task = self._interrupt_tasks.get(turn_id)
            if task is None or task.done():
                task = asyncio.create_task(self._interrupt_turn_handles_async(turn_id))
                self._interrupt_tasks[turn_id] = task
        try:
            await task
        finally:
            with self._interrupt_state_lock:
                if self._interrupt_tasks.get(turn_id) is task and task.done():
                    self._interrupt_tasks.pop(turn_id, None)

    async def _interrupt_turn_handles_async(self, turn_id: str) -> None:
        while True:
            with self._interrupt_state_lock:
                handles = list(self._interrupt_handles.get(turn_id, set()))
            if not handles:
                with self._interrupt_state_lock:
                    self._interrupt_handles.pop(turn_id, None)
                return
            for handle in handles:
                cancel = getattr(handle, "cancel", None)
                if callable(cancel):
                    with contextlib.suppress(Exception):
                        result = cancel()
                        if asyncio.iscoroutine(result):
                            await result
                with self._interrupt_state_lock:
                    bucket = self._interrupt_handles.get(turn_id)
                    if bucket:
                        bucket.discard(handle)
                        if not bucket:
                            self._interrupt_handles.pop(turn_id, None)

    def register_interrupt_handle(self, turn_id: str | None, handle: Any) -> None:
        if not turn_id:
            return
        with self._interrupt_state_lock:
            bucket = self._interrupt_handles.setdefault(turn_id, set())
            bucket.add(handle)

    def release_interrupt_handle(self, turn_id: str | None, handle: Any) -> None:
        if not turn_id:
            return
        with self._interrupt_state_lock:
            bucket = self._interrupt_handles.get(turn_id)
            if not bucket:
                return
            bucket.discard(handle)
            if not bucket:
                self._interrupt_handles.pop(turn_id, None)


def _target_name_required_result(
    *,
    available_names: list[str],
    argument: str,
    canonical_path: str = "",
    name: str = "",
) -> CapabilityResult:
    payload = {
        "error_code": "target_name_required",
        "argument": argument,
        "available_names": list(available_names),
    }
    if canonical_path:
        payload["canonical_path"] = canonical_path
    if name:
        payload["name"] = name
    target_text = ", ".join(available_names) if available_names else "(none)"
    capability = canonical_path or name or "this capability"
    return CapabilityResult(
        status=RuntimeStatus.INVALID,
        text=f"{argument} is required for this capability",
        structured=payload,
        llm_text=(
            f"{argument} is required for {capability}. "
            f"Available names: {target_text}. "
            f"Retry with args.{argument} set to one of these names."
        ),
    )


def _target_discovery_alias(descriptor: CapabilityDescriptor) -> str:
    configured = str(descriptor.metadata.get("target_discovery_alias") or "").strip()
    if configured:
        return configured
    if descriptor.target_kind == "endpoint":
        return "list_channel_endpoints"
    if descriptor.target_kind == "proactive_task":
        return "list_proactive_tasks"
    if descriptor.target_kind == "provider":
        return {
            "web_search": "inspect_web_search",
        }.get(descriptor.module_id, "")
    return ""


def _capability_spec_payload(descriptor: CapabilityDescriptor) -> dict[str, Any]:
    canonical = descriptor.canonical_path or descriptor.name
    display = descriptor.display_name or descriptor.name
    call_names: list[str] = []
    for value in (canonical, descriptor.name, display, *descriptor.aliases):
        normalized = str(value or "").strip()
        if normalized and normalized not in call_names:
            call_names.append(normalized)
    return {
        "canonical_path": canonical,
        "name": descriptor.name,
        "display_name": display,
        "family": descriptor.family,
        "guidance": descriptor.guidance.model_dump(mode="json"),
        "module_id": descriptor.module_id,
        "call_names": call_names,
        "aliases": list(descriptor.aliases),
        "input_schema": dict(
            descriptor.mcp_input_schema
            if descriptor.InputModel is None
            else descriptor.InputModel.model_json_schema(mode="validation")
        ),
        "output_schema": dict(
            descriptor.mcp_output_schema
            if descriptor.OutputModel is None
            else descriptor.OutputModel.model_json_schema(mode="validation")
        ),
        "source": descriptor.source,
        "target_kind": descriptor.target_kind,
        "target_id": descriptor.target_id,
        "metadata": dict(descriptor.metadata or {}),
    }
