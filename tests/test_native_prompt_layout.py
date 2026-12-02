from __future__ import annotations

from types import SimpleNamespace

import pytest

from pal.core.native_prompt_layout import NativePromptLayout
from pal.core.prompt_compiler import PromptCompiler
from pal.shared.prompting import PromptAssemblyContext, PromptFragment
from tests.core_factory import build_context
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def layout(native_module):
    if not getattr(native_module, "PROMPT_LAYOUT_ENABLED", False):
        pytest.skip("native prompt layout required")
    return NativePromptLayout(native_module)


def fragment(section, target, title="", content="text", priority=100, **meta):
    return PromptFragment(section, title, content, priority, {"prompt_target": target, **meta})


def context_for(fragments):
    fragments = tuple(fragments)
    context = build_context()
    context.prompt_fragment_registry.register(SimpleNamespace(provider_id="fixture", module_id="fixture",
        build_prompt_fragments=lambda _: list(fragments)))
    return context


def test_native_layout_matches_portable_for_all_sections_and_ordering(layout, monkeypatch):
    fragments = [fragment(section, "system", priority=5) for section in (
        "system_surfaces", "rules", "identity", "tool_policy", "source_of_truth", "priority",
        "mutation_policy", "prompt_context_policy", "memory_system")]
    fragments += [fragment(section, "developer", priority=4) for section in (
        "persona", "role_contract", "operating_guidance", "task_flow", "tool_routing", "tool_efficiency",
        "memory_routing", "skill_learning", "knowledge_storage_boundary", "requirements_brief",
        "requirements_policy", "task_acceptance", "task_acceptance_policy", "output_contract")]
    fragments += [fragment("persona", "developer", "Z", priority=4), fragment("persona", "developer", "A", priority=4)]
    fragments += [fragment("memory", "user_context", block_id=block) for block in (
        "memory_working_memory", "l1_recent_context_a", "memory_current_summary", "other", "l1_recent_context_b")]
    fragments += [fragment("artifact", "user_context"), fragment("runtime", "runtime_reminder", block_id="skill_guide"),
                  fragment("task_flow", "runtime_reminder", block_id="task_flow", source_priority=2),
                  fragment("control", "runtime_reminder", title="Control"),
                  fragment("memory", "user_context", content="   "),
                  fragment("memory", "user_context", content="", block_id="l1_recent_context_call", role="assistant", tool_calls=[{}])]
    context = context_for(reversed(fragments))
    try:
        assembly = PromptAssemblyContext(metadata={"observation_blocks": ["observation"], "finalization_directive": "finish"})
        portable = PromptCompiler(context).build_prompt_ir(assembly)
        for method in ("_order_system_blocks", "_order_developer_blocks", "_order_user_context_blocks",
                       "_order_runtime_reminder_blocks", "_normalize_prompt_section", "_validate_prompt_target"):
            monkeypatch.setattr(PromptCompiler, method, lambda *a, **kw: pytest.fail("native layout used portable decision"))
        actual = PromptCompiler(context, layout).build_prompt_ir(assembly)
        assert actual == portable
        # The same fragment plan produces exact grouped/escaped wire text.
        old_compiler = PromptCompiler(context)
        native_compiler = PromptCompiler(context, layout)
        assert native_compiler._render_system_blocks(actual.system_blocks) == old_compiler._render_system_blocks(portable.system_blocks)
        assert native_compiler._render_system_blocks(actual.developer_blocks) == old_compiler._render_system_blocks(portable.developer_blocks)
        assert native_compiler._render_runtime_reminder_guidance(actual.runtime_reminder_blocks) == old_compiler._render_runtime_reminder_guidance(portable.runtime_reminder_blocks)
    finally:
        context.execution_runtime.shutdown()


@pytest.mark.parametrize("section,target", [("unknown", "system"), ("identity", "developer"), ("artifact", "runtime_reminder")])
def test_native_layout_public_validation_matches_portable(layout, section, target):
    context = context_for([fragment(section, target)])
    try:
        with pytest.raises(ValueError) as expected:
            PromptCompiler(context).build_prompt_ir(PromptAssemblyContext())
        with pytest.raises(ValueError) as actual:
            PromptCompiler(context, layout).build_prompt_ir(PromptAssemblyContext())
        assert str(actual.value) == str(expected.value)
    finally:
        context.execution_runtime.shutdown()
