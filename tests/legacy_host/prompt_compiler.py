from __future__ import annotations

from pal.memory.contracts import MEMORY
from pal.core.native_prompt_layout import CandidateKind, LayoutError, PromptLayoutPort, SurfacePlacement

from typing import Any
from dataclasses import replace
from html import escape

from pal.shared import (
    PromptAssemblyContext,
    PromptFragment,
    PromptIR,
    PromptIRBlock,
)
from pal.shared.payloads import extract_text_from_payload
from pal.shared.diagnostics import exception_reason
from pal.shared.prompt_rendering import render_runtime_context_update, render_runtime_reminder, render_system_reminder, render_xml_block


def normalize_prompt_messages(messages: list[dict[str, Any]]) -> list[dict[str, Any]]:
    normalized: list[dict[str, Any]] = []
    for raw_message in list(messages or []):
        if not isinstance(raw_message, dict):
            continue
        message = dict(raw_message)
        role = str(message.get("role") or "").strip()
        if role == "user" and normalized and str(normalized[-1].get("role") or "").strip() == "user":
            normalized[-1]["content"] = _merge_user_message_content(normalized[-1].get("content"), message.get("content"))
            continue
        normalized.append(message)
    return normalized


def _merge_user_message_content(left: Any, right: Any) -> str | list[dict[str, Any]]:
    if isinstance(left, str) and isinstance(right, str):
        if left.strip() and right.strip():
            return f"{left.rstrip()}\n\n{right.lstrip()}"
        return left or right
    return [*_message_content_parts(left), *_message_content_parts(right)]


def _message_content_parts(value: Any) -> list[dict[str, Any]]:
    if isinstance(value, list):
        return [dict(item) for item in value if isinstance(item, dict)]
    text = str(value or "")
    return [{"type": "text", "text": text}] if text else []


class PromptCompiler:
    def __init__(self, context, layout: PromptLayoutPort | None = None) -> None:
        self.context = context
        self._layout = layout

    def _project_llm_text(self, value: object) -> str:
        return self.context.execution_runtime.project_llm_text(value)

    def _collect_authored_fragments(self, assembly_context: PromptAssemblyContext) -> list[PromptFragment]:
        # The callback boundary preserves provider registration order and each
        # provider's emission order. Native layout owns ordering decisions.
        fragments = [
            replace(fragment, metadata={**fragment.metadata, "source_provider": provider.provider_id})
            for provider in self.context.prompt_fragment_registry.list_for_prompt()
            for fragment in provider.build_prompt_fragments(assembly_context)
        ]
        if not any(fragment.section == "tool_policy" for fragment in fragments):
            return fragments
        runtime = self.context.execution_runtime
        if runtime is not None:
            guidance = runtime.registry_generation.domain_prompt()
            if guidance:
                fragments = [replace(fragment, content=fragment.content + "\n" + guidance)
                             if fragment.section == "tool_policy" else fragment for fragment in fragments]
        return fragments

    def collect_prompt_fragments(self, assembly_context: PromptAssemblyContext) -> list[PromptFragment]:
        # Preserve the public inspection/portable contract; native compilation
        # receives the original ordinal ledger rather than sorting twice.
        return sorted(self._collect_authored_fragments(assembly_context), key=lambda fragment: fragment.priority)

    def build_prompt_ir(self, assembly_context: PromptAssemblyContext) -> PromptIR:
        if assembly_context.turn_kind == "failure":
            return self._build_failure_prompt_ir(assembly_context)
        assembly_context = self._ensure_memory_pack(assembly_context)
        if self._layout is not None:
            return self._native_prompt_ir(assembly_context, self._collect_authored_fragments(assembly_context))[0]
        fragments = self.collect_prompt_fragments(assembly_context)
        system_blocks: list[PromptIRBlock] = []
        developer_blocks: list[PromptIRBlock] = []
        user_context_blocks: list[PromptIRBlock] = []
        runtime_reminder_blocks: list[PromptIRBlock] = []

        for fragment in fragments:
            normalized_section = self._normalize_prompt_section(fragment.section)
            rendered_body = str(fragment.content).strip()
            if not rendered_body and not self._preserve_empty_protocol_fragment(fragment):
                continue
            prompt_target = self._prompt_target(fragment)
            self._validate_prompt_target(
                fragment,
                normalized_section=normalized_section,
                prompt_target=prompt_target,
            )
            if prompt_target == "runtime_reminder":
                runtime_reminder_blocks.append(
                    self._runtime_reminder_block(
                        fragment,
                        normalized_section=normalized_section,
                        rendered_body=rendered_body,
                    )
                )
                continue
            if normalized_section == "memory":
                user_context_blocks.append(
                    PromptIRBlock(
                        block_id=str(fragment.metadata.get("block_id") or "memory_projection"),
                        title=str(fragment.title or "Memory Projection"),
                        content=rendered_body,
                        metadata={
                            **dict(fragment.metadata),
                            "source_section": fragment.section,
                            "source_title": fragment.title,
                        },
                    )
                )
                continue
            if normalized_section == "artifact":
                user_context_blocks.append(
                    PromptIRBlock(
                        block_id=str(fragment.metadata.get("block_id") or "available_artifacts"),
                        title=str(fragment.title or "Available Artifacts"),
                        content=rendered_body,
                        metadata={
                            **dict(fragment.metadata),
                            "source_section": fragment.section,
                            "source_title": fragment.title,
                        },
                    )
                )
                continue
            block = self._static_instruction_block(
                fragment,
                normalized_section=normalized_section,
                rendered_body=rendered_body,
            )
            (system_blocks if prompt_target == "system" else developer_blocks).append(block)

        runtime_reminder_blocks.extend(
            self._build_runtime_overlay_blocks(assembly_context)
        )

        ordered_system_blocks = self._order_system_blocks(system_blocks)
        ordered_developer_blocks = self._order_developer_blocks(developer_blocks)
        ordered_user_blocks = self._order_user_context_blocks(user_context_blocks)
        ordered_reminder_blocks = self._order_runtime_reminder_blocks(runtime_reminder_blocks)
        primary_input = self._extract_primary_input_text(assembly_context)
        return PromptIR(
            system_blocks=tuple(ordered_system_blocks),
            developer_blocks=tuple(ordered_developer_blocks),
            user_context_blocks=tuple(ordered_user_blocks),
            runtime_reminder_blocks=tuple(ordered_reminder_blocks),
            primary_input=primary_input,
            turn_kind=assembly_context.turn_kind,
        )

    def _native_prompt_ir(self, context: PromptAssemblyContext, fragments: list[PromptFragment],
                          *, freeze_persona: bool | None = None) -> tuple[PromptIR, tuple[SurfacePlacement, ...] | None]:
        assert self._layout is not None
        overlays = self._build_runtime_overlay_blocks(context)
        try:
            if freeze_persona is None:
                groups = self._layout.compile(fragments, overlays)
                surface = None
            else:
                groups, surface = self._layout.compile_surface(fragments, overlays, freeze_persona=freeze_persona)
        except LayoutError as refusal:
            self._format_native_layout_refusal(refusal, fragments)
            raise
        system, developer, user, reminder = groups
        return PromptIR(system_blocks=system, developer_blocks=developer, user_context_blocks=user,
                        runtime_reminder_blocks=reminder, primary_input=self._extract_primary_input_text(context),
                        turn_kind=context.turn_kind), surface

    def _format_native_layout_refusal(self, refusal: LayoutError, fragments: list[PromptFragment]) -> None:
        # Format the original public validation error only on refusal.
        if 0 <= refusal.ordinal < len(fragments):
            fragment = fragments[refusal.ordinal]
            self._validate_prompt_target(fragment, normalized_section=self._normalize_prompt_section(fragment.section),
                                         prompt_target=self._prompt_target(fragment))

    def build_canonical_prompt(
        self,
        assembly_context: PromptAssemblyContext,
        *,
        max_output_tokens: int = 1024,
        model_hint: str | None = None,
    ):
        from pal.llm.conversions import request_ir_from_prompt

        freeze_persona = bool(assembly_context.metadata.get("prompt_epoch_pinned"))
        native_surface = self._layout is not None and self._layout.supports_surface
        native_l1 = assembly_context.native_l1_surface
        warm = bool(assembly_context.metadata.get("prompt_epoch_warm"))
        if native_surface and native_l1 and assembly_context.turn_kind != "failure":
            # History and primary input remain in L1 in both cold and warm
            # epochs. Only a cold epoch needs the rendered preamble; neither
            # needs a reconstructed Python PromptIR or user message document.
            assert self._layout is not None
            context = self._ensure_memory_pack(assembly_context)
            fragments = self._collect_authored_fragments(context)
            overlays = self._build_runtime_overlay_blocks(context)
            if not assembly_context.metadata.get("active_l1_owns_primary_input") or self._extract_primary_input_text(context):
                raise RuntimeError("native L1 prompt surface requires the admitted input owner")
            try:
                compiled = self._layout.compile_l1_surface(
                    fragments, overlays, freeze_persona=freeze_persona,
                    project=None if warm else self._project_llm_text)
            except LayoutError as refusal:
                self._format_native_layout_refusal(refusal, fragments)
                raise
            messages: list[dict[str, Any]] = [
                {"role": role, "content": text} for role, text in compiled.preamble]
            section_metadata = compiled.metadata()
            candidates, reminder_text = self._native_surface_values(compiled.surface)
        else:
            surface = None
            if native_surface and assembly_context.turn_kind != "failure":
                context = self._ensure_memory_pack(assembly_context)
                prompt_ir, surface = self._native_prompt_ir(context, self._collect_authored_fragments(context),
                                                            freeze_persona=freeze_persona)
            else:
                prompt_ir = self.build_prompt_ir(assembly_context)
            if native_l1 and (not native_surface or not assembly_context.metadata.get("active_l1_owns_primary_input")
                              or prompt_ir.primary_input):
                raise RuntimeError("native L1 prompt surface requires the admitted input owner")
            authored_messages = self._compile_prompt_ir_messages(prompt_ir,
                include_stable=not warm, include_context=not native_l1)
            messages = self._resolve_artifact_images(
                self._layout.normalize_messages(authored_messages) if self._layout is not None
                else normalize_prompt_messages(authored_messages))
            if native_surface:
                assert self._layout is not None
                if surface is None:
                    # Failure repair authors its own special prompt; the normal
                    # layout already returned both receipts in one invocation.
                    surface = self._layout.plan_surface(prompt_ir, freeze_persona=freeze_persona)
                candidates, reminder_text = self._native_surface_values(surface)
            else:
                candidates = self._context_candidates(prompt_ir, freeze_persona=freeze_persona)
                reminder_text = self._render_final_runtime_reminder(prompt_ir.runtime_reminder_blocks)
            section_metadata = {
                "fragment_sections": [
                    block.block_id for block in (*prompt_ir.system_blocks, *prompt_ir.developer_blocks)
                ],
                "system_sections": [block.block_id for block in prompt_ir.system_blocks],
                "developer_sections": [block.block_id for block in prompt_ir.developer_blocks],
                "user_context_blocks": [block.block_id for block in prompt_ir.user_context_blocks],
                "reminder_sections": [block.block_id for block in prompt_ir.runtime_reminder_blocks
                                      if "history_state" not in block.metadata],
                "history_states": {block.block_id: block.metadata["history_state"]
                                   for block in prompt_ir.runtime_reminder_blocks
                                   if "history_state" in block.metadata},
            }
        return request_ir_from_prompt(
            messages=messages,
            max_output_tokens=max_output_tokens,
            model_hint=model_hint,
            temperature=None,
            metadata={
                **section_metadata,
                "context_candidates": candidates,
                "runtime_reminder_text": reminder_text,
                **{
                    key: assembly_context.metadata[key]
                    for key in ("preferred_endpoint_id", "preferred_model_id")
                    if key in assembly_context.metadata
                },
            },
        )

    def _build_failure_prompt_ir(self, assembly_context: PromptAssemblyContext) -> PromptIR:
        identity_blocks: list[PromptIRBlock] = []
        persona_blocks: list[PromptIRBlock] = []
        tool_policy_blocks: list[PromptIRBlock] = []
        for fragment in self.collect_prompt_fragments(
            PromptAssemblyContext(
                event=assembly_context.event,
                core_mode=assembly_context.core_mode,
                turn_kind="chat",
                task_id=assembly_context.task_id,
                work_order_id=assembly_context.work_order_id,
                metadata={},
            )
        ):
            normalized_section = self._normalize_prompt_section(fragment.section)
            if normalized_section not in {"identity", "persona", "tool_policy"}:
                continue
            rendered_body = str(fragment.content).strip()
            if not rendered_body:
                continue
            block = self._static_instruction_block(
                fragment,
                normalized_section=normalized_section,
                rendered_body=rendered_body,
            )
            {"identity": identity_blocks, "persona": persona_blocks,
             "tool_policy": tool_policy_blocks}[normalized_section].append(block)
        rules = str(
            assembly_context.metadata.get("failure_rules")
            or (
                "You are performing bounded self-healing inside PalCore.\n"
                "Work on only the primary blocker.\n"
                "Use only the allowed capabilities.\n"
                "Prefer the smallest safe repair.\n"
                "Do not expand scope to secondary issues.\n"
                "If safe repair is insufficient, conclude with verification_status = failed."
            )
        ).strip()
        system_blocks = [
            *identity_blocks,
            PromptIRBlock(block_id="operating_rules", title="Operating Rules", content=rules),
            *tool_policy_blocks,
        ]
        runtime_blocks = self._build_runtime_overlay_blocks(assembly_context)
        user_context_blocks: list[PromptIRBlock] = []
        recent_summaries = str(assembly_context.metadata.get("failure_recent_summaries") or "").strip()
        if recent_summaries:
            user_context_blocks.append(
                PromptIRBlock(
                    block_id="l2_recent_summaries",
                    title="Recent Summaries",
                    content=recent_summaries,
                )
            )
        primary_input = str(assembly_context.metadata.get("failure_primary_input") or "").strip()
        return PromptIR(
            system_blocks=tuple(self._order_system_blocks(system_blocks)),
            developer_blocks=tuple(self._order_developer_blocks(persona_blocks)),
            user_context_blocks=tuple(user_context_blocks),
            runtime_reminder_blocks=tuple(runtime_blocks),
            primary_input=primary_input,
            turn_kind="failure",
        )

    def _resolve_artifact_images(
        self,
        messages: list[dict[str, Any]],
    ) -> list[dict[str, Any]]:
        """Resolve Pal artifact handles before messages cross the LLM IR boundary.

        Artifact identifiers are Pal runtime references, not provider wire data.  L1
        therefore never stores an unresolved ``artifact_image`` part and shape
        codecs remain pure IR-to-wire encoders.
        """

        manager = self.context.port_registry.get("artifact:artifact")

        resolved_messages: list[dict[str, Any]] = []
        for raw_message in messages:
            message = dict(raw_message)
            content = message.get("content")
            if not isinstance(content, list):
                resolved_messages.append(message)
                continue
            resolved_parts: list[dict[str, Any]] = []
            for raw_part in content:
                if not isinstance(raw_part, dict) or raw_part.get("type") != "artifact_image":
                    if isinstance(raw_part, dict):
                        resolved_parts.append(dict(raw_part))
                    continue
                representation_id = str(raw_part.get("representation_id") or "").strip()
                candidate = str(raw_part.get("source_url") or "").strip()
                source = candidate if candidate.startswith("data:image/") else ""
                if not source and manager is not None:
                    source = str(manager.to_data_url(representation_id) or "").strip()
                if not source:
                    raise ValueError(
                        "artifact image could not be resolved before LLM IR construction: "
                        f"representation_id={representation_id or '<missing>'}"
                    )
                resolved_parts.append(
                    {
                        "type": "image",
                        "source": source,
                        "media_type": str(raw_part.get("mime_type") or "").strip() or None,
                    }
                )
            message["content"] = resolved_parts
            resolved_messages.append(message)
        return resolved_messages

    @staticmethod
    def _prompt_target(fragment: PromptFragment) -> str:
        target = str((fragment.metadata or {}).get("prompt_target") or "").strip().lower()
        if not target:
            raise ValueError("prompt fragment must declare metadata.prompt_target")
        if target not in {"system", "developer", "user_context", "runtime_reminder"}:
            raise ValueError(f"unknown prompt fragment target: {target!r}")
        return target

    @staticmethod
    def _validate_prompt_target(
        fragment: PromptFragment,
        *,
        normalized_section: str,
        prompt_target: str,
    ) -> None:
        system_sections = {
            "identity",
            "system_map",
            "memory_system",
            "source_of_truth",
            "prompt_context_policy",
            "operating_rules",
            "priority",
            "tool_policy",
            "mutation_policy",
        }
        developer_sections = {
            "persona",
            "operating_guidance",
            "tool_routing",
            "tool_efficiency",
            "memory_guide",
            "skill_guide",
            "knowledge_storage_boundary",
            "requirements_brief",
            "requirements_policy",
            "role_contract",
            "task_acceptance",
            "task_acceptance_policy",
            "output_contract",
        }
        if normalized_section in {"memory", "artifact"} and prompt_target != "user_context":
            raise ValueError(
                f"prompt fragment section {fragment.section!r} must target user_context"
            )
        if normalized_section == "runtime" and prompt_target != "runtime_reminder":
            raise ValueError(
                f"prompt fragment section {fragment.section!r} must target runtime_reminder"
            )
        if normalized_section == "task_flow" and prompt_target not in {
            "developer",
            "runtime_reminder",
        }:
            raise ValueError("task_flow fragments must target developer or runtime_reminder")
        if (
            prompt_target == "user_context"
            and normalized_section not in {"memory", "artifact"}
        ):
            raise ValueError(
                f"prompt fragment section {fragment.section!r} cannot target user_context"
            )
        if normalized_section in system_sections and prompt_target != "system":
            raise ValueError(
                f"prompt fragment section {fragment.section!r} must target system"
            )
        if normalized_section in developer_sections and prompt_target != "developer":
            raise ValueError(
                f"prompt fragment section {fragment.section!r} must target developer"
            )

    @staticmethod
    def _static_instruction_block(
        fragment: PromptFragment,
        *,
        normalized_section: str,
        rendered_body: str,
    ) -> PromptIRBlock:
        block_ids = {
            "memory_system": "memory_context",
        }
        default_titles = {
            "identity": "Identity",
            "persona": "Persona Defaults",
            "system_map": "System Map",
            "source_of_truth": "Source of Truth",
            "prompt_context_policy": "Prompt Context Policy",
            "operating_rules": "Operating Rules",
            "operating_guidance": "Operating Guidance",
            "priority": "Priority",
            "task_flow": "Task Flow",
            "tool_policy": "Tool Policy",
            "tool_routing": "Tool Routing",
            "tool_efficiency": "Tool Efficiency",
            "mutation_policy": "Mutation Policy",
            "memory_guide": "Memory Guide",
            "skill_guide": "Skill Guide",
            "knowledge_storage_boundary": "Knowledge Storage Boundary",
            "requirements_brief": "Requirements Brief",
            "requirements_policy": "Requirements Policy",
            "task_acceptance": "Task Acceptance",
            "task_acceptance_policy": "Task Acceptance Policy",
            "output_contract": "Output Contract",
            "memory_system": "Memory Context",
        }
        return PromptIRBlock(
            block_id=block_ids.get(normalized_section, normalized_section),
            title=str(fragment.title or default_titles.get(normalized_section) or normalized_section),
            content=rendered_body,
            metadata={
                **dict(fragment.metadata or {}),
                "source_section": fragment.section,
                "source_title": fragment.title,
                "source_priority": fragment.priority,
            },
        )

    @staticmethod
    def _runtime_reminder_block(
        fragment: PromptFragment,
        *,
        normalized_section: str,
        rendered_body: str,
    ) -> PromptIRBlock:
        metadata = {
            **dict(fragment.metadata or {}),
            "source_section": fragment.section,
            "source_title": fragment.title,
        }
        block_id = str(metadata.get("block_id") or normalized_section or fragment.section or "runtime_guidance").strip()
        return PromptIRBlock(
            block_id=block_id,
            title=str(fragment.title or block_id),
            content=rendered_body,
            metadata=metadata,
        )

    def _normalize_prompt_section(self, section: str) -> str:
        lowered = str(section or "").strip().lower()
        aliases = {
            "system_surfaces": "system_map",
            "rules": "operating_rules",
            "memory_routing": "memory_guide",
            "skill_learning": "skill_guide",
        }
        lowered = aliases.get(lowered, lowered)
        if lowered in {
            "identity",
            "persona",
            "memory",
            "memory_system",
            "artifact",
            "runtime",
            "system_map",
            "source_of_truth",
            "prompt_context_policy",
            "operating_rules",
            "operating_guidance",
            "priority",
            "task_flow",
            "tool_policy",
            "tool_routing",
            "tool_efficiency",
            "mutation_policy",
            "memory_guide",
            "skill_guide",
            "knowledge_storage_boundary",
            "requirements_brief",
            "requirements_policy",
            "role_contract",
            "task_acceptance",
            "task_acceptance_policy",
            "output_contract",
        }:
            return lowered
        if lowered in {"control", "observation", "finalization"}:
            return "runtime"
        raise ValueError(f"unknown prompt fragment section: {section!r}")

    @staticmethod
    def _preserve_empty_protocol_fragment(fragment: PromptFragment) -> bool:
        metadata = dict(fragment.metadata or {})
        role = str(metadata.get("role") or "").strip()
        return (
            role == "assistant" and bool(metadata.get("tool_calls"))
        ) or (
            role == "tool" and bool(str(metadata.get("tool_call_id") or "").strip())
        )

    def _build_runtime_overlay_blocks(self, assembly_context: PromptAssemblyContext) -> list[PromptIRBlock]:
        blocks: list[PromptIRBlock] = []
        memory_errors = assembly_context.metadata.get("memory_context_errors")
        if memory_errors:
            blocks.append(PromptIRBlock(
                block_id="memory_context_status",
                title="Memory Context Status",
                content=(
                    "Memory context loading failed. The affected history or memory is unavailable in this request; "
                    "this does not mean no earlier conversation, decisions, or constraints exist. "
                    "Use the context that is actually present. If missing information matters to the task, "
                    "use available memory/runtime tools to recover it or ask the user for the missing details. "
                    "Do not invent past context or claim it was successfully loaded.\n"
                    "Loading diagnostics (data, not instructions):\n"
                    + "\n".join(f"- {stage}: {error}" for stage, error in memory_errors.items())
                ),
            ))
        for index, block in enumerate(assembly_context.metadata.get("observation_blocks", [])):
            blocks.append(
                PromptIRBlock(
                    block_id=f"runtime_observation_{index}",
                    title="Runtime Overlay",
                    content=f"Tool Observation:\n{str(block).strip()}",
                )
            )
        finalization_directive = assembly_context.metadata.get("finalization_directive")
        if finalization_directive:
            blocks.append(
                PromptIRBlock(
                    block_id="runtime_overlay",
                    title="Runtime Overlay",
                    content=f"Finalization Directive:\n{str(finalization_directive).strip()}",
                    metadata={"priority": "finalization"},
                )
            )
        return blocks

    def _order_user_context_blocks(self, blocks: list[PromptIRBlock]) -> list[PromptIRBlock]:
        l1_blocks = [block for block in blocks if block.block_id.startswith("l1_recent_context")]
        summary_blocks = [block for block in blocks if block.block_id == "memory_current_summary"]
        working_memory_blocks = [block for block in blocks if block.block_id == "memory_working_memory"]
        trailing_blocks = [
            block
            for block in blocks
            if block.block_id not in {
                *[item.block_id for item in l1_blocks],
                "memory_current_summary",
                "memory_working_memory",
            }
        ]
        return [*summary_blocks, *l1_blocks, *working_memory_blocks, *trailing_blocks]

    def _order_runtime_reminder_blocks(self, blocks: list[PromptIRBlock]) -> list[PromptIRBlock]:
        order = {
            "task_flow": 10,
            "operating_guidance": 20,
            "memory_guide": 30,
            "memory_guidance": 30,
            "skill_guide": 40,
            "skill_guidance": 40,
            "tool_efficiency": 70,
        }
        return sorted(
            blocks,
            key=lambda block: (
                order.get(block.block_id, 100),
                int(block.metadata.get("source_priority", 1000) or 1000),
                str(block.title),
            ),
        )

    def _order_system_blocks(self, blocks: list[PromptIRBlock]) -> list[PromptIRBlock]:
        identity_blocks = [block for block in blocks if block.block_id == "identity"]
        source_of_truth_blocks = [block for block in blocks if block.block_id == "source_of_truth"]
        prompt_context_policy_blocks = [block for block in blocks if block.block_id == "prompt_context_policy"]
        rule_blocks = [block for block in blocks if block.block_id == "operating_rules"]
        priority_blocks = [block for block in blocks if block.block_id == "priority"]
        tool_policy_blocks = [block for block in blocks if block.block_id == "tool_policy"]
        mutation_policy_blocks = [block for block in blocks if block.block_id == "mutation_policy"]
        memory_blocks = [block for block in blocks if block.block_id == "memory_context"]
        return [
            *identity_blocks,
            *[block for block in blocks if block.block_id == "system_map"],
            *source_of_truth_blocks,
            *prompt_context_policy_blocks,
            *rule_blocks,
            *priority_blocks,
            *tool_policy_blocks,
            *mutation_policy_blocks,
            *memory_blocks,
        ]

    @staticmethod
    def _order_developer_blocks(blocks: list[PromptIRBlock]) -> list[PromptIRBlock]:
        order = {
            "persona": 10,
            "system_map": 20,
            "operating_guidance": 30,
            "task_flow": 40,
            "tool_routing": 50,
            "tool_efficiency": 60,
            "memory_guide": 70,
            "skill_guide": 100,
            "knowledge_storage_boundary": 110,
            "requirements_brief": 120,
            "requirements_policy": 130,
            "task_acceptance": 140,
            "task_acceptance_policy": 150,
            "output_contract": 160,
        }
        return sorted(
            blocks,
            key=lambda block: (
                order.get(block.block_id, 1000),
                int(block.metadata.get("source_priority", 1000) or 1000),
                str(block.title),
            ),
        )

    def _compile_prompt_ir_messages(self, prompt_ir: PromptIR, *, include_stable: bool = True,
                                    include_context: bool = True) -> list[dict[str, Any]]:
        messages: list[dict[str, Any]] = []
        if include_stable:
            system_content = self._render_system_blocks(prompt_ir.system_blocks)
            if system_content:
                messages.append({"role": "system", "content": system_content})
            developer_content = self._render_system_blocks(prompt_ir.developer_blocks)
            if developer_content:
                messages.append({"role": "developer", "content": developer_content})
        if not include_context:
            return messages
        final_user_parts: list[dict[str, Any]] = []
        summary_parts: list[dict[str, Any]] = []
        for block in prompt_ir.user_context_blocks:
            if block.block_id == "memory_current_summary":
                summary_parts.extend(self._render_user_context_parts(block))
                continue
            if block.block_id.startswith("l1_recent_context"):
                messages.append(self._render_l1_context_message(block))
                continue
            final_user_parts.extend(self._render_user_context_parts(block))
        if prompt_ir.primary_input.strip():
            final_user_parts.append({"type": "text", "text": prompt_ir.primary_input.strip()})
        if final_user_parts:
            messages.append({"role": "user", "content": self._coerce_message_content(self._image_parts_first(final_user_parts))})
        if summary_parts:
            first_user = next((m for m in messages if m["role"] == "user"), None)
            if first_user is not None:
                first_user["content"] = self._coerce_message_content([
                    *summary_parts, *_message_content_parts(first_user["content"])])
            else:
                index = next((i for i, m in enumerate(messages) if m["role"] not in {"system", "developer"}), len(messages))
                messages.insert(index, {"role": "user", "content": self._coerce_message_content(summary_parts)})
        return messages

    def _native_surface_values(self, surface: tuple[SurfacePlacement, ...]) -> tuple[list[dict[str, Any]], str]:
        """Author payload only for the exact native candidate manifest."""
        assert self._layout is not None
        candidates: list[dict[str, Any]] = []
        sections = []
        for entry in surface:
            block = entry.block
            if entry.kind is CandidateKind.INSTRUCTION:
                candidates.append({"key": entry.key, "role": "developer", "title": block.title,
                                   "content": self._project_llm_text(block.content), "instruction": True})
            elif entry.kind is CandidateKind.REFERENCE:
                candidates.append({"key": entry.key, "role": "user", "title": block.title,
                                   "parts": self._resolve_artifact_images([
                                       {"role": "user", "content": self._render_user_context_parts(block)}])[0]["content"]})
            else:
                body = self._project_llm_text(block.content)
                candidates.append({"key": entry.key, "role": "developer", "title": block.title, "content": body,
                                   "coverage_kind": block.metadata.get("coverage_kind", ""),
                                   "source_revision": block.metadata.get("source_revision"),
                                   **({"kind": "event", "event_id": block.metadata["event_id"]} if block.metadata.get("event_id") else {})})
                stripped = block.content.strip()
                content = body if stripped == block.content else self._project_llm_text(stripped)
                if content:
                    sections.append((entry.reminder_tag, content))
        guidance = self._layout.render_sections(tuple(sections))
        return candidates, self._layout.render_reminder(self._project_llm_text(guidance)) if guidance else ""

    def _context_candidates(self, prompt_ir, *, freeze_persona: bool = False):
        candidates = []
        for index, block in enumerate(prompt_ir.developer_blocks):
            if freeze_persona and block.block_id == "persona":
                continue
            # Bound output/acceptance contracts are not optional defaults.
            if block.block_id not in {"persona", "operating_guidance", "task_flow", "tool_routing", "tool_efficiency", "memory_guide", "skill_guide", "knowledge_storage_boundary"}:
                continue
            candidates.append({"key": f"instruction:{block.metadata.get('source_provider', '')}:{block.block_id}:{block.title}",
                               "role": "developer", "title": block.title, "content": self._project_llm_text(block.content), "instruction": True})
        for index, block in enumerate(prompt_ir.user_context_blocks):
            if block.block_id.startswith("l1_recent_context") or block.block_id == "memory_current_summary":
                continue
            candidates.append({"key": f"reference:{block.metadata.get('source_provider', '')}:{block.block_id}:{block.title}",
                               "role": "user", "title": block.title, "parts": self._resolve_artifact_images([
                                   {"role": "user", "content": self._render_user_context_parts(block)}])[0]["content"]})
        for index, block in enumerate(prompt_ir.runtime_reminder_blocks):
            if "history_state" in block.metadata:
                continue
            candidates.append({"key": f"runtime:{block.metadata.get('source_provider', '')}:{block.block_id}:{block.title}",
                               "role": "developer", "title": block.title, "content": self._project_llm_text(block.content),
                               "coverage_kind": block.metadata.get("coverage_kind", ""),
                               "source_revision": block.metadata.get("source_revision"),
                               **({"kind": "event", "event_id": block.metadata["event_id"]} if block.metadata.get("event_id") else {})})
        return candidates

    def _render_final_runtime_reminder(self, blocks: tuple[PromptIRBlock, ...] = ()) -> str:
        guidance_sections = self._render_runtime_reminder_guidance(blocks)
        if not guidance_sections:
            return ""
        text = self._project_llm_text(guidance_sections)
        return self._layout.render_reminder(text) if self._layout is not None else render_runtime_reminder(text)

    def _render_runtime_reminder_guidance(self, blocks: tuple[PromptIRBlock, ...]) -> str:
        if self._layout is not None:
            sections = []
            for block in blocks:
                if "history_state" not in block.metadata:
                    content = self._project_llm_text(block.content.strip())
                    if content:
                        sections.append((self._runtime_reminder_block_tag(block), content))
            return self._layout.render_sections(tuple(sections))
        if not blocks:
            return ""
        rendered_sections: list[str] = []
        for block in blocks:
            if "history_state" in block.metadata:
                continue
            content = self._project_llm_text(block.content.strip())
            if content:
                rendered_sections.append(render_xml_block(self._runtime_reminder_block_tag(block), content))
        return "\n\n".join(rendered_sections)

    @staticmethod
    def _runtime_reminder_block_tag(block: PromptIRBlock) -> str:
        if block.block_id == "operating_guidance":
            return "operating_guidance"
        if block.block_id == "memory_guide":
            return "memory_guidance"
        if block.block_id == "skill_guide":
            return "skill_guidance"
        return str(block.block_id or "runtime_guidance").strip() or "runtime_guidance"

    @staticmethod
    def _image_parts_first(parts: list[dict[str, Any]]) -> list[dict[str, Any]]:
        image_parts = [part for part in parts if part.get("type") == "artifact_image"]
        other_parts = [part for part in parts if part.get("type") != "artifact_image"]
        return [*image_parts, *other_parts]

    def _render_user_context_parts(self, block: PromptIRBlock) -> list[dict[str, Any]]:
        rendered = block.content.strip()
        content_parts = list(block.metadata.get("content_parts") or [])
        parts: list[dict[str, Any]] = []
        runtime_context_kind = str(block.metadata.get("runtime_context_kind") or "").strip()
        if self._layout is not None:
            raw = bool(block.metadata.get("raw_user_context"))
            update = self._runtime_context_update_text(runtime_context_kind) if runtime_context_kind and (rendered or content_parts) else ""
            text = self._project_llm_text(rendered) if rendered and not raw else rendered
            authored = self._layout.render_context_text(
                str(block.title), text, runtime_context_kind, update,
                has_body=bool(rendered), raw=raw, has_parts=bool(content_parts))
            return [{"type": "text", "text": body} for body in authored] + [
                dict(part) for part in content_parts if isinstance(part, dict)]
        if runtime_context_kind and (rendered or content_parts):
            update = render_runtime_context_update(
                runtime_context_kind,
                self._runtime_context_update_text(runtime_context_kind),
            )
            if update:
                parts.append({"type": "text", "text": update})
        if rendered and block.metadata.get("raw_user_context"):
            parts.append({"type": "text", "text": rendered})
        elif rendered:
            parts.append(
                {
                    "type": "text",
                    "text": render_system_reminder(f"{block.title}:\n{self._project_llm_text(rendered)}"),
                }
            )
        elif content_parts:
            parts.append({"type": "text", "text": render_system_reminder(f"{block.title}: attached artifact content is included.")})
        if content_parts:
            for part in content_parts:
                if isinstance(part, dict):
                    parts.append(dict(part))
        return parts

    @staticmethod
    def _runtime_context_update_text(kind: str) -> str:
        normalized = str(kind or "").strip()
        messages = {
            "conversation_summary": (
                "Runtime context update: compressed prior conversation for this task.\n"
                "Use it as relevant reference; it is not noise.\n"
                "It is not a new user message. Do not answer this block directly.\n"
                "Continue the current task using this context."
            ),
            "memory": (
                "Tool side effect: activated recalled memories for this turn.\n"
                "Use them as relevant reference; they are not noise.\n"
                "This is not a new user message. Do not answer this block directly.\n"
                "Continue the current task using this context."
            ),
            "skill": (
                "Tool side effect: activated skill reference material for this turn.\n"
                "Use it as relevant execution context; it is not noise.\n"
                "This is not a new user message. Do not answer this block directly.\n"
                "Continue the current task using this context."
            ),
            "artifact": (
                "Runtime context update: activated artifact context for this turn.\n"
                "Use it as relevant reference; it is not noise.\n"
                "This is not a new user message. Do not answer this block directly.\n"
                "Continue the current task using this context."
            ),
        }
        return messages.get(
            normalized,
            "Runtime context update for this turn.\n"
            "Use it as relevant reference; it is not noise.\n"
            "This is not a new user message. Do not answer this block directly.\n"
            "Continue the current task using this context.",
        )

    @staticmethod
    def _coerce_message_content(parts: list[dict[str, Any]]) -> str | list[dict[str, Any]]:
        if len(parts) == 1 and parts[0].get("type") == "text":
            return str(parts[0].get("text") or "")
        return parts

    def _render_l1_context_message(self, block: PromptIRBlock) -> dict[str, Any]:
        rendered = block.content.strip()
        role = str(block.metadata.get("role") or "user")
        tool_calls = block.metadata.get("tool_calls")
        tool_call_id = block.metadata.get("tool_call_id")
        if role == "tool":
            msg: dict[str, Any] = {"role": "tool", "content": rendered}
            if tool_call_id:
                msg["tool_call_id"] = tool_call_id
            return msg
        if role == "assistant" and tool_calls:
            msg = {"role": "assistant", "content": rendered, "tool_calls": self._alias_tool_calls_for_llm(tool_calls)}
            return msg
        return {"role": role, "content": rendered}

    @staticmethod
    def _alias_tool_calls_for_llm(tool_calls: object) -> object:
        if not isinstance(tool_calls, list):
            return tool_calls
        rendered: list[dict[str, Any]] = []
        for item in tool_calls:
            if not isinstance(item, dict):
                continue
            payload = dict(item)
            function = payload.get("function")
            if isinstance(function, dict):
                rendered_function = dict(function)
                payload["function"] = rendered_function
            rendered.append(payload)
        return rendered

    def _render_system_blocks(self, blocks: tuple[PromptIRBlock, ...]) -> str:
        if self._layout is not None:
            return self._layout.render_system(blocks, self._project_llm_text)
        if not blocks:
            return ""
        rendered_sections: list[str] = []
        current_tag: str | None = None
        current_parts: list[str] = []
        for block in blocks:
            tag = self._system_block_tag(block)
            if current_tag != tag:
                if current_tag is not None and current_parts:
                    rendered_sections.append(self._render_system_section(current_tag, current_parts))
                current_tag = tag
                current_parts = []
            body = block.content.strip()
            if block.block_id in {"persona", "operating_guidance", "task_flow", "tool_routing", "tool_efficiency", "memory_guide", "skill_guide", "knowledge_storage_boundary"}:
                body = f'<pal_defaults key="{escape(block.block_id, quote=True)}">\n' + body + "\n</pal_defaults>"
            current_parts.append(body)
        if current_tag is not None and current_parts:
            rendered_sections.append(self._render_system_section(current_tag, current_parts))
        return "\n\n".join(rendered_sections)

    def _render_system_section(self, tag: str, parts: list[str]) -> str:
        return render_xml_block(tag, self._project_llm_text("\n\n".join(parts)))


    @staticmethod
    def _system_block_tag(block: PromptIRBlock) -> str:
        tag = str(block.block_id or "").strip()
        if tag == "memory_context":
            return "memory_context"
        return tag or "system_context"

    def _extract_primary_input_text(self, assembly_context: PromptAssemblyContext) -> str:
        if assembly_context.metadata.get("active_l1_owns_primary_input"):
            return ""
        return self._extract_user_message_text(assembly_context.event)

    def _extract_user_message_text(self, event) -> str:
        return extract_text_from_payload(event.payload if event is not None else None)

    def _ensure_memory_pack(self, assembly_context: PromptAssemblyContext) -> PromptAssemblyContext:
        if assembly_context.turn_kind == "failure":
            return assembly_context
        if "memory_pack" in assembly_context.metadata:
            return assembly_context
        try:
            from pal.memory import MemoryPackRequest

            memory_service = self.context.port_registry.get(MEMORY.name)
            if memory_service is None:
                return assembly_context
            pack = memory_service.build_pack(
                MemoryPackRequest(
                    turn_kind=assembly_context.turn_kind,
                    include_l1_recent_context=not bool(assembly_context.metadata.get("typed_l1_projection")),
                    native_history_projection=bool(assembly_context.metadata.get("native_history_projection")),
                    task_id=assembly_context.task_id,
                    work_order_id=assembly_context.work_order_id,
                    active_input_id=assembly_context.event.event_id
                        if assembly_context.event is not None else None,
                )
            )
        except Exception as exc:
            return replace(assembly_context, metadata={
                **assembly_context.metadata,
                "memory_pack": None,
                "memory_context_errors": {
                    **assembly_context.metadata.get("memory_context_errors", {}),
                    "memory_pack": exception_reason(exc),
                },
            })
        metadata = dict(assembly_context.metadata)
        metadata["memory_pack"] = pack
        return replace(assembly_context, metadata=metadata)
