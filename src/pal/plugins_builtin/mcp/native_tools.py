"""Project one Manager snapshot onto an installed native plugin generation."""
from collections.abc import Callable
from dataclasses import replace
import os
import time
from pathlib import Path
from typing import Any

from jsonschema import Draft202012Validator, ValidationError
from referencing import Registry
from referencing.exceptions import Unresolvable

from pal.core.module_registry import MODULE_TIER_DETACHABLE
from pal.execution.contracts import CapabilityCall
from pal.execution.native_tool_facet import (
    FacetApprovalPolicy, FacetArtifactPort, FacetToolDescriptor, FacetReceipt, FacetToolHandler, FacetToolOutcome, FacetToolSession,
)
from pal.execution.tool_facade import EffectReceipt, McpToolOutput, render_invalid_arguments
from pal.execution.tool_registry import CompiledToolRecord, ToolRegistryGeneration, compile_registry_generation
from pal.mcp.artifact_inputs import resolve_local_input
from pal.mcp.compiler import McpToolCall
from pal.mcp.model import McpDiscoverySnapshot
from pal.mcp.plugin import McpManagerPluginProvider, _STARTUP_RESCAN_TIMEOUT_SECONDS
from pal.plugins_builtin.native_service_guard import check_service_root
from pal.plugins_builtin.native_tool_support import (
    FacetRegister, NativeToolMountError, _settle, facet_descriptor, mount_native_tool_provider,
)
from pal.shared import RuntimeStatus
from pal.shared.tool_protocol import EffectOutcome, RetryDirective


class _ResidentMcp(McpManagerPluginProvider):
    def start_attachment(self) -> None:
        super()._ensure_manager_started()
        # The Manager binds its endpoint before completing initial discovery.
        deadline = time.monotonic() + _STARTUP_RESCAN_TIMEOUT_SECONDS
        while not self.last_health.get("last_rescan_at"):
            if time.monotonic() >= deadline:
                raise NativeToolMountError("mcp: initial discovery timed out")
            time.sleep(0.05)
            self._ensure_manager_started()
        self._refresh_projection()

    def _ensure_manager_started(self) -> None:
        # Never replace a lost owner behind an existing projection.
        if self.process is None or self.process.poll() is not None:
            raise NativeToolMountError("mcp: Manager exited")
        health = self.client.health_sync()
        self._check_owner(health)
        self.last_health = health

    def _request_or_error(self, method: str, params: dict[str, Any] | None = None, *, start_manager: bool = True) -> dict[str, Any]:
        # Even read_server must check the exact PID before issuing its RPC.
        return super()._request_or_error(method, params, start_manager=True)

    def call_tool(self, server_id: str, tool_name: str, arguments: dict[str, Any]) -> dict[str, Any]:
        self._ensure_manager_started()
        return self.client.call_tool_sync(server_id, tool_name, arguments)

    def render_prompt(self, server_id: str, prompt_name: str, arguments: dict[str, Any]) -> dict[str, Any]:
        self._ensure_manager_started()
        return self.client.render_prompt_sync(server_id, prompt_name, arguments)

    def _cleanup_stale_endpoint(self) -> None:
        if any(os.path.lexists(path) for path in (self.client.socket_path, self.client.port_path)):
            raise NativeToolMountError("mcp: endpoint still occupied")

    def _check_owner(self, health: dict[str, Any]) -> None:
        self._validate_health(health)
        status = self._process_status()
        if (status is None or status[1] is not None or self._pid_from_health(health) != status[0]
                or health.get("shutdown_requested") is not False):
            raise NativeToolMountError("mcp: manager ownership unavailable")

    def _retire_existing_manager(self, health: dict[str, Any]) -> None:
        self._check_owner(health)
        process = self.process
        if process is None:
            raise NativeToolMountError("mcp: missing Manager process")
        self.client.shutdown_sync()
        if process.wait(timeout=10) != 0:
            raise NativeToolMountError("mcp: Manager failed to shut down")

    def _refresh_projection(self) -> None:
        payload = self.client.snapshot_sync()
        self._check_owner(payload)
        snapshots = tuple(McpDiscoverySnapshot.from_dict(row) for row in payload["snapshots"])
        if not payload.get("last_rescan_at") or len(snapshots) != payload["attached_count"]:
            raise NativeToolMountError("mcp: incomplete Manager projection")
        self.projection = self.compiler.compile(
            module_id="mcp", snapshots=snapshots, invoker=self,
        )
        self.last_health = payload
        self.last_error = str(payload.get("last_error") or "")


def _handler(record: CompiledToolRecord, generation: ToolRegistryGeneration,
             artifacts: FacetArtifactPort | None = None) -> FacetToolHandler:
    if not record.is_mcp:
        raise NativeToolMountError("mcp: unexpected internal record")
    action = record.binding.callable
    if artifacts is not None:
        if not isinstance(action, McpToolCall) or not action.inputs.fields:
            raise NativeToolMountError("mcp: unexpected artifact binding")

        def resolve(artifact_id: str, representation: str, call: CapabilityCall) -> str:
            return resolve_local_input(lambda: artifacts.info_for_turn(artifact_id, call.meta["turn_id"]), representation)

        action = replace(action, artifact_resolver=resolve)
    # A service schema must never cause a network fetch on the resident lane.
    registry = Registry()
    inputs = Draft202012Validator(record.input_schema, registry=registry)
    outputs = Draft202012Validator(record.output_schema, registry=registry)
    tool = record.binding.descriptor.metadata["mcp"]["kind"] == "tool"
    default_output = record.output_schema == McpToolOutput.model_json_schema(mode="validation")

    def project_output(candidate: dict[str, Any]) -> Any:
        if tool:
            raw = candidate["raw_result"]
            candidate = ({
                "content": list(raw.get("content") or ()),
                "structured_content": raw.get("structuredContent"),
                "is_error": bool(raw.get("isError")),
            } if default_output else raw.get("structuredContent"))
        return candidate

    def validate_output(candidate: Any) -> None:
        try:
            outputs.validate(candidate)
        except (ValidationError, Unresolvable) as exc:
            raise TypeError(str(exc)) from exc

    def invoke(args: dict[str, Any], ctx: dict[str, Any]) -> FacetToolOutcome:
        try:
            inputs.validate(args)
        except (ValidationError, Unresolvable) as exc:
            return FacetToolOutcome(
                False, render_invalid_arguments(record.alias, exc, record.input_schema),
                structured={"error": {"code": "invalid_arguments", "retry": "correct_input"}},
                status="error", receipt=FacetReceipt("rejected", EffectOutcome.NOT_STARTED, RetryDirective.CORRECT_INPUT),
            )
        call = CapabilityCall(name=record.canonical_path, args=args,
                              meta={"turn_id": ctx["turn_id"], "call_id": ctx["call_id"]})
        result = action(call)
        if tool and result.status == RuntimeStatus.OK:
            # A successful tools/call is already externally applied. A
            # contract failure cannot make it safe to repeat the effect.
            result = replace(result, effect_receipt=EffectReceipt(outcome=EffectOutcome.APPLIED))
        external = (project_output(result.structured), validate_output) if result.status == RuntimeStatus.OK else None
        settled = _settle(record, generation, result, external_output=external)
        return FacetToolOutcome(settled.ok, settled.content, structured=settled.structured, status=settled.status,
                                provider_id=record.source, receipt=settled.receipt)

    return invoke


def register_service_native_tools(register: FacetRegister, runtime_root: Path,
                                  set_approval_policy: Callable[[FacetApprovalPolicy], None], *, enabling: bool = False) -> FacetToolSession:
    check_service_root(runtime_root, "mcp", enabling=enabling)
    provider = _ResidentMcp(runtime_root, core_context=None)
    provider._cleanup_stale_endpoint()
    static = mount_native_tool_provider(
        register, provider, module_id="mcp", lifecycle_scope=MODULE_TIER_DETACHABLE, detachable=True,
        actions=("inspect_mcp_state", "list_mcp_servers", "read_mcp_server"),
    )

    def close() -> None:
        try:
            if static.close:
                static.close()
        finally:
            provider.projection = None
            if provider.process is not None:
                provider.stop_manager()

    try:
        provider.start_attachment()
        projection = provider.projection
        if projection is None:
            raise NativeToolMountError("mcp: missing Manager projection")
        subtree = projection.mounted_subtree
        generation = compile_registry_generation(generation_id=1, mounted_subtrees={"mcp": subtree})
        search = dict(static.search_records)
        records = {**generation.direct_aliases, **generation.indirect_aliases}

        def bind(port: FacetArtifactPort, descriptor: FacetToolDescriptor) -> FacetToolHandler:
            record = records[descriptor.alias]
            if facet_descriptor(record, generation) != descriptor:
                raise NativeToolMountError("mcp: changed artifact consumer declaration")
            return _handler(record, generation, port)

        consumers = {}
        for alias, record in records.items():
            action = record.binding.callable
            if isinstance(action, McpToolCall) and action.inputs.fields:
                consumers[alias] = bind
            register(facet_descriptor(record, generation), _handler(record, generation))
            search[alias] = generation.search_records[alias]
        return FacetToolSession(close=close, search_records=search, artifact_consumers=consumers)
    except BaseException:
        close()
        raise


def register_native_tools(register: FacetRegister, runtime_root: Path,
                          set_approval_policy: Callable[[FacetApprovalPolicy], None]) -> FacetToolSession:
    raise NativeToolMountError("mcp: requires an installed resident service")
