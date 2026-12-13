"""Resident agent business services shared by native and legacy hosts."""
from __future__ import annotations

from pathlib import Path
from typing import Any, Protocol, TYPE_CHECKING

from tests.legacy_host.prompt_debug_log import (append_prompt_debug_log, render_llm_outcome_debug_log,
    render_prompt_debug_log, render_reply_debug_log, summarize_last_provider_payload)
from pal.core.turns import ExternalTurnContext, TurnContinuation
from pal.failure import FailureSignal, FailureUserFeedback
from pal.failure.contracts import FailureHandlingResult, FailureRecoveryPort
from pal.failure.presentation import render_failure_feedback_text
from pal.foundation.log_paths import pal_log_path
from pal.foundation import AttachmentSpec
from pal.execution.contracts import CapabilityResult
from pal.execution.tool_facade import EffectOutcome, EffectReceipt
from pal.llm.contracts import LLMGenerationResult
from pal.llm.ir import LLMRequestIR
from pal.shared import PromptAssemblyContext, PromptFragment, RuntimeStatus, ToolExecutionResult
from pal.shared.ports import ServiceRef
from pal.shared.tool_protocol import ToolDefinitionIR

if TYPE_CHECKING:
    from pal.core.main_context import MainContext
    from tests.legacy_host.module_lifecycle import ModuleLifecyclePort
    from tests.legacy_host.prompt_compiler import PromptCompiler
    from pal.core.runtime_config import RuntimeConfig
    from pal.core.tool_surface import ToolSurface


class _AgentBusinessState(Protocol):
    @property
    def prompt_log_enabled(self) -> bool: ...


class ResidentAgentServices:
    """No turn admission, event loop, or Python turn-program authority."""

    context: MainContext
    config: RuntimeConfig
    state: _AgentBusinessState
    module_lifecycle: ModuleLifecyclePort
    prompt_compiler: PromptCompiler
    tool_surface: ToolSurface
    failure_recovery: ServiceRef[FailureRecoveryPort]

    def publish_module_capabilities(self, module_id: str) -> list[str]:
        return self.module_lifecycle.publish_module_capabilities(module_id)

    def withdraw_module_capabilities(self, module_id: str) -> list[str]:
        return self.module_lifecycle.withdraw_module_capabilities(module_id)

    def detach_module(self, module_id: str) -> str:
        return self.module_lifecycle.detach_module(module_id)

    def reattach_module(self, module_id: str) -> str:
        return self.module_lifecycle.reattach_module(module_id)

    def collect_prompt_fragments(self, assembly_context: PromptAssemblyContext) -> list[PromptFragment]:
        return self.prompt_compiler.collect_prompt_fragments(assembly_context)

    def build_prompt_ir(self, assembly_context: PromptAssemblyContext):
        return self.prompt_compiler.build_prompt_ir(assembly_context)

    def build_canonical_prompt(
        self,
        assembly_context: PromptAssemblyContext,
        *,
        max_output_tokens: int = 1024,
        model_hint: str | None = None,
    ):
        return self.prompt_compiler.build_canonical_prompt(
            assembly_context,
            max_output_tokens=max_output_tokens,
            model_hint=model_hint,
        )

    def _build_llm_tool_contracts(self) -> list[dict[str, object]]:
        return self.tool_surface.build_llm_tool_contracts()

    def _frozen_llm_tool_definitions(self) -> tuple[ToolDefinitionIR, ...] | None:
        return self.tool_surface.frozen_definitions()

    async def handle_failure_async(
        self,
        signal: FailureSignal,
        *,
        origin: str,
        route: str | None = None,
        conversation_context: dict[str, Any] | None = None,
    ) -> FailureHandlingResult:
        return await self.failure_recovery.current.handle_failure_async(
            signal,
            origin=origin,
            route=route,
            conversation_context=conversation_context,
        )

    def _render_failure_feedback_text(self, feedback: FailureUserFeedback) -> str:
        return render_failure_feedback_text(feedback)

    def _should_enter_failure_flow_for_tool_result(self, tool_result: ToolExecutionResult) -> bool:
        if tool_result.ok:
            return False
        return (tool_result.structured or {}).get("error_code") == "handler_exception"

    def _debug_log_prompt(self, *args) -> None:
        if not self._prompt_log_enabled_from_args(*args):
            return
        request = _last_arg_of_type(args, LLMRequestIR)
        if request is None:
            return
        self._append_prompt_log(render_prompt_debug_log(request, context=self._prompt_debug_context(*args)))

    def _debug_log_outcome(self, *args) -> None:
        if not self._prompt_log_enabled_from_args(*args):
            return
        outcome = _last_arg_of_type(args, LLMGenerationResult)
        if outcome is None:
            return
        provider_payload = summarize_last_provider_payload(self.context.port_registry.get("llm:llm"))
        self._append_prompt_log(
            render_llm_outcome_debug_log(
                outcome,
                provider_payload=provider_payload,
                context=self._prompt_debug_context(*args),
            )
        )

    def _debug_log_reply(self, *args) -> None:
        if not self._prompt_log_enabled_from_args(*args):
            return
        text = str(args[-1] if args else "")
        self._append_prompt_log(render_reply_debug_log(text, context=self._prompt_debug_context(*args)))

    @staticmethod
    def _prompt_debug_context(*args) -> dict[str, Any]:
        for item in args:
            if isinstance(item, (TurnContinuation, ExternalTurnContext)):
                return {"turn_id": item.turn_id}
        return {}

    def _prompt_log_enabled_from_args(self, *args) -> bool:
        for item in args:
            if isinstance(item, (TurnContinuation, ExternalTurnContext)):
                return bool(item.turn_settings_snapshot.get("prompt_log_enabled"))
        request = _last_arg_of_type(args, LLMRequestIR)
        if request is not None and "prompt_log_enabled" in request.metadata:
            return bool(request.metadata.get("prompt_log_enabled"))
        return bool(self.state.prompt_log_enabled)

    def _append_prompt_log(self, text: str) -> None:
        root = self.config.runtime_root
        if root is None:
            print(text)
            return
        log_path = pal_log_path(Path(root))
        append_prompt_debug_log(log_path, text)


    async def send_attachment_for_turn(self, turn_id: str | None, attachment: AttachmentSpec) -> CapabilityResult:
        normalized_turn_id = str(turn_id or "").strip()
        if not normalized_turn_id:
            return CapabilityResult(
                status=RuntimeStatus.INVALID,
                effect_receipt=EffectReceipt(outcome=EffectOutcome.NOT_STARTED),
                text="turn_id is required",
                llm_text="Could not send attachment: turn_id is required.",
                structured={"reason": "turn_id_required", "error_code": "turn_id_required", "kind": "rejected", "retry": "correct_input"},
            )
        continuation = self.active_turn_context(normalized_turn_id)
        if not isinstance(continuation, (TurnContinuation, ExternalTurnContext)):
            return CapabilityResult(
                status=RuntimeStatus.NOT_FOUND,
                effect_receipt=EffectReceipt(outcome=EffectOutcome.NOT_STARTED),
                text="active turn not found",
                llm_text="Could not send attachment: active turn not found.",
                structured={"reason": "turn_not_active", "error_code": "turn_not_active", "kind": "rejected", "retry": "correct_input", "turn_id": normalized_turn_id},
            )
        if continuation.delivery_binding is None:
            return CapabilityResult(
                status=RuntimeStatus.UNSUPPORTED,
                effect_receipt=EffectReceipt(outcome=EffectOutcome.NOT_STARTED),
                text="active turn has no delivery authority",
                llm_text="Could not send attachment: active turn has no delivery authority.",
                structured={
                    "reason": "delivery_authority_missing", "error_code": "delivery_authority_missing", "kind": "rejected", "retry": "correct_input",
                    "turn_id": normalized_turn_id,
                },
            )
        path = Path(attachment.path).expanduser()
        if not path.is_file():
            return CapabilityResult(
                status=RuntimeStatus.NOT_FOUND,
                effect_receipt=EffectReceipt(outcome=EffectOutcome.NOT_STARTED),
                text=f"attachment file not found: {path}",
                llm_text=f"Could not send attachment: file not found at {path}.",
                structured={"reason": "file_not_found", "error_code": "file_not_found", "kind": "rejected", "retry": "correct_input", "path": str(path)},
            )
        try:
            resolved = path.resolve()
        except Exception:
            resolved = path
        channel_runtime = self.context.port_registry.get("channel:channel")
        queue_attachment = getattr(channel_runtime, "queue_attachment", None)
        if not callable(queue_attachment):
            return CapabilityResult(
                status=RuntimeStatus.UNSUPPORTED,
                effect_receipt=EffectReceipt(outcome=EffectOutcome.NOT_STARTED),
                text="channel runtime does not support attachments",
                llm_text="Could not send attachment: channel runtime does not support attachments.",
                structured={"reason": "attachment_not_supported", "error_code": "attachment_not_supported", "kind": "rejected", "retry": "correct_input"},
            )
        normalized = AttachmentSpec(
            path=str(resolved),
            caption=str(attachment.caption or ""),
            file_name=str(attachment.file_name or resolved.name),
            mime_type=str(attachment.mime_type or ""),
        )
        attachment_id = queue_attachment(continuation.delivery_binding, normalized)
        return CapabilityResult(
            status=RuntimeStatus.OK,
            text=f"queued attachment: {normalized.file_name}",
            llm_text=f"Queued attachment for delivery: {normalized.file_name}.",
            structured={
                "attachment_id": attachment_id,
                "path": normalized.path,
                "file_name": normalized.file_name,
                "mime_type": normalized.mime_type,
            },
        )


def _last_arg_of_type(args: tuple[Any, ...], expected_type):
    for item in reversed(args):
        if isinstance(item, expected_type):
            return item
    return None
