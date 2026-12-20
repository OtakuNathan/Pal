"""Project one Manager snapshot onto an installed native plugin generation."""
from collections.abc import Awaitable, Callable
from dataclasses import dataclass, replace
import time
from pathlib import Path
from typing import Any

from jsonschema import Draft202012Validator, ValidationError
from referencing import Registry
from referencing.exceptions import Unresolvable

from pal.skill.native_publication import publish_declarations
from pal.foundation.manager_process import manager_exit
from pal.core.module_registry import MODULE_TIER_DETACHABLE
from pal.execution.contracts import CapabilityCall, CapabilityResult
from pal.execution.native_tool_facet import (
    FacetApprovalPolicy, FacetArtifactPort, FacetProjection, FacetToolDescriptor, FacetReceipt, FacetToolHandler, FacetToolOutcome, FacetToolSession,
)
from pal.execution.tool_facade import EffectReceipt, McpToolOutput, render_invalid_arguments
from pal.execution.tool_registry import CompiledToolRecord, ToolRegistryGeneration, compile_registry_generation
from pal.mcp.artifact_inputs import resolve_local_input
from pal.mcp.compiler import McpToolCall
from pal.mcp.model import McpDiscoverySnapshot
from pal.mcp.plugin import McpManagerPluginProvider, _STARTUP_RESCAN_TIMEOUT_SECONDS
from pal.plugins_builtin.native_service_guard import check_service_root, reclaim_manager_socket
from pal.plugins_builtin.native_tool_support import (
    FacetRegister, NativeToolMountError, _settle, facet_descriptor, mount_native_tool_provider,
)
from pal.shared import RuntimeStatus
from pal.shared.introspection import IntrospectionCall, IntrospectionResult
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

    def _cleanup_stale_endpoint(self) -> None:
        reclaim_manager_socket(self.runtime_root, "mcp", self.client.socket_path, self.client.port_path)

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

    def detach_server(self, call: IntrospectionCall) -> IntrospectionResult:
        self._ensure_manager_started()
        result = super().detach_server(call)
        if not isinstance(result, IntrospectionResult):
            raise NativeToolMountError("mcp: invalid detach result")
        return result

    def _refresh_projection(self) -> None:
        # Management actions invalidate the view. Compile only on the
        # resident's subsequent staging request, never inside the action.
        self.projection = None

    def stage_projection(self) -> None:
        payload = self.client.snapshot_sync()
        self._check_owner(payload)
        snapshots = tuple(McpDiscoverySnapshot.from_dict(row) for row in payload["snapshots"])
        if not payload.get("last_rescan_at") or len(snapshots) != payload["attached_count"]:
            raise NativeToolMountError("mcp: incomplete Manager projection")
        attachments = payload["attachments"]
        if (not isinstance(attachments, dict) or attachments.keys() != {row.server_id for row in snapshots}
                or any(not isinstance(value, str) or not value for value in attachments.values())):
            raise NativeToolMountError("mcp: invalid Manager attachment map")
        self.projection = self.compiler.compile(
            module_id="mcp", snapshots=snapshots, invoker=_BoundInvoker(self, dict(attachments)),
        )
        self.last_health = payload
        self.last_error = str(payload.get("last_error") or "")


@dataclass(frozen=True)
class _BoundInvoker:
    owner: _ResidentMcp
    attachments: dict[str, str]

    def call_tool(self, server_id: str, tool_name: str, arguments: dict[str, Any]) -> dict[str, Any]:
        self.owner._ensure_manager_started()
        return self.owner.client.request_sync("bound_call_tool", {
            "server_id": server_id, "attachment_id": self.attachments[server_id],
            "tool_name": tool_name, "arguments": arguments,
        })

    def render_prompt(self, server_id: str, prompt_name: str, arguments: dict[str, Any]) -> dict[str, Any]:
        self.owner._ensure_manager_started()
        return self.owner.client.request_sync("bound_render_prompt", {
            "server_id": server_id, "attachment_id": self.attachments[server_id],
            "prompt_name": prompt_name, "arguments": arguments,
        })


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

    def project_output(candidate: dict[str, Any] | None) -> Any:
        if candidate is None:
            return None  # The output schema settles a missing response.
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
                model_metadata={"recovery": "Correct the reported arguments against the MCP tool schema."},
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
                                provider_id=record.source, receipt=settled.receipt,
                                affordances=settled.affordances, model_metadata=settled.model_metadata,
                                refresh_projection=(not settled.ok
                                                    and (result.structured or {}).get("error_code") in {
                                                        "mcp_protocol_error", "mcp_stale_attachment",
                                                    }))

    return invoke


def _with_reader(handler, reader, fields):
    async def resolve(args, ctx):
        converted = dict(args)
        for field, representation in fields.items():
            value = args.get(field)
            if not isinstance(value, dict) or set(value) != {"artifact_id"}:
                continue
            try:
                converted[field] = await reader(value["artifact_id"], representation, ctx["turn_id"])
            except (ValueError, RuntimeError, LookupError, OSError):
                return FacetToolOutcome(False, "Artifact unavailable. Use search_artifacts to locate a current artifact before retrying.",
                                        receipt=FacetReceipt("rejected", EffectOutcome.NOT_STARTED, RetryDirective.CORRECT_INPUT),
                                        model_metadata={"recovery": "Check the current attachment with search_artifacts."})
        return handler(converted, ctx)
    return resolve


PAL_TOOL_FACET_API = 2


def register_service_native_tools(register: FacetRegister, runtime_root: Path,
                                  set_approval_policy: Callable[[FacetApprovalPolicy], None], *, enabling: bool = False,
                                  reader: Callable[[str, str, str], Awaitable[str]] | None = None) -> FacetToolSession:
    check_service_root(runtime_root, "mcp", enabling=enabling)
    provider = _ResidentMcp(runtime_root, core_context=None)
    provider._cleanup_stale_endpoint()
    controls = ("rescan_mcp_servers", "manage_mcp_server")

    def register_static(descriptor: FacetToolDescriptor, handler: FacetToolHandler) -> None:
        if descriptor.alias not in controls:
            return register(descriptor, handler)

        def change(args: dict[str, Any], ctx: dict[str, Any]) -> FacetToolOutcome:
            if ctx["batch_size"] != 1:
                return FacetToolOutcome(False, "Run this catalogue change as a single call.", status="rejected",
                                        model_metadata={"recovery": "Run this catalogue change as a single call."},
                                        receipt=FacetReceipt("rejected", EffectOutcome.NOT_STARTED, RetryDirective.CORRECT_INPUT))
            outcome = handler(args, ctx)
            if outcome.receipt and outcome.receipt.kind != "rejected":
                outcome.refresh_projection = True
            return outcome

        register(descriptor, change)

    def control_custody(result: CapabilityResult) -> None:
        # The Manager applies control effects before the reply. Publication
        # failure must preserve that receipt and cannot undo the RPC.
        if result.effect_receipt is None:
            raise NativeToolMountError("mcp: missing Manager control receipt")

    static = mount_native_tool_provider(
        register_static, provider, module_id="mcp", lifecycle_scope=MODULE_TIER_DETACHABLE, detachable=True,
        actions=("inspect_mcp_state", "list_mcp_servers", "read_mcp_server", *controls),
        custody={name: control_custody for name in controls},
    )

    def close() -> None:
        try:
            if static.close:
                static.close()
        finally:
            provider.projection = None
            if provider.process is not None:
                provider.stop_manager()

    def project(register: FacetRegister) -> FacetToolSession:
        provider.stage_projection()
        projection = provider.projection
        if projection is None:
            raise NativeToolMountError("mcp: missing Manager projection")
        subtree = projection.mounted_subtree
        generation = compile_registry_generation(generation_id=1, mounted_subtrees={"mcp": subtree})
        search = {}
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
            handler = _handler(record, generation)
            if reader and isinstance(action, McpToolCall) and action.inputs.fields:
                handler = _with_reader(handler, reader, action.inputs.fields)
            register(facet_descriptor(record, generation), handler)
            search[alias] = generation.search_records[alias]
        return FacetToolSession(search_records=search, artifact_consumers=consumers,
                                publication=publish_declarations(projection.skills),
                                projection=FacetProjection(frozenset(records), project))

    try:
        provider.start_attachment()
        dynamic = project(register)
        return replace(dynamic, close=close, manager_pid=provider.process.pid if provider.process is not None else None,
                       manager_exit=manager_exit(provider.process), search_records={**static.search_records, **dynamic.search_records})
    except BaseException:
        close()
        raise


def register_native_tools(register: FacetRegister, runtime_root: Path,
                          set_approval_policy: Callable[[FacetApprovalPolicy], None]) -> FacetToolSession:
    raise NativeToolMountError("mcp: requires an installed resident service")
