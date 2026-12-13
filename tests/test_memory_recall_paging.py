"""Memory bodies reach the output snapshots intact, through default and explicitly selected providers."""
from tests.core_factory import build_core
from pathlib import Path

import pytest

from tests.legacy_host.runtime import PalCore
from pal.execution.contracts import ToolCallBudget
from pal.memory import MemoryService, register_with_core as register_memory
from pal.memory.repository import L3ProviderSelector
from pal.plugins.l3 import MockL3Plugin, register_with_core as register_l3
from pal.shared.tool_protocol import new_tool_call
from pal.memory.native_recall import NativeRecallPolicy
from pal.memory.recall import PortableRecallPolicy
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture(params=["portable", "native"])
def recall_policy(request):
    if request.param == "native":
        module = request.getfixturevalue("native_module")
        if getattr(module, "MEMORY_RECALL_ENABLED", 0) != 1:
            pytest.skip("native recall requires the full history image")
        return NativeRecallPolicy(module)
    return PortableRecallPolicy()


@pytest.mark.parametrize("view", ["summary", "origin"])
@pytest.mark.parametrize("explicit_provider", [False, True])
def test_long_memory_can_be_read_completely_from_snapshot(view, explicit_provider, recall_policy):
    core = build_core()
    runtime = core.context.execution_runtime
    memory = MemoryService(recall_policy=recall_policy)
    body = "  pagination 原始记忆\n" + "    保留缩进与内容。\n" * 500 + "完整结尾\n  "
    record = {
        "document_id": "fact:paging", "scope": "system", "title": "pagination",
        "summary": body if view == "summary" else "pagination short summary",
        "search_text": body if view == "origin" else "pagination short original",
    }
    try:
        register_memory(core.context, memory)
        provider = MockL3Plugin(records=[record])
        register_l3(core.context, provider)
        core.publish_module_capabilities("memory")
        core.publish_module_capabilities(provider.module_id)
        runtime.begin_tool_result_turn(turn_id="read-memory", scope_key="paging-test")
        args = {"queries": ["pagination"], "view": view}
        if explicit_provider:
            args["provider_id"] = provider.provider_id
        result = runtime.invoke_direct_tool(
            new_tool_call(name="recall_memory", args=args,
                          call_id="memory-result"),
            budget=ToolCallBudget(max_output_chars=500, preview_chars=300),
            turn_id="read-memory",
        )
        assert result.kind == "complete", result
        assert len(result.snapshot_refs) == 1
        restored = Path(result.snapshot_refs[0].path).read_text(encoding="utf-8")
        assert f"[fact:paging]: {body}\n</recalled_memories>" in restored
        from pal.memory.contracts import MemoryPackRequest
        from pal.memory.prompt import MemoryPromptFragmentProvider
        from pal.shared import PromptAssemblyContext
        pack = memory.build_pack(MemoryPackRequest(turn_kind="chat"))
        for turn_id in ("read-memory", "read-memory", "next-turn"):
            fragments = MemoryPromptFragmentProvider().build_prompt_fragments(PromptAssemblyContext(
                metadata={"memory_pack": pack, "typed_l1_projection": True, "turn_id": turn_id}))
            assert not any("recalled_memories" in fragment.content for fragment in fragments)
        payload = result.output
        key = "summary" if view == "summary" else "search_text"
        assert payload["hits_preview"][0][key] == body
    finally:
        runtime.shutdown()


@pytest.mark.parametrize("explicit_provider", [False, True])
def test_all_selected_hits_remain_available_in_snapshot(explicit_provider, recall_policy):
    core = build_core()
    runtime = core.context.execution_runtime
    memory = MemoryService(recall_policy=recall_policy)
    records = [{"document_id": f"fact:item-{index}", "scope": "system", "title": "many hits",
                "summary": f"record-{index}: " + "complete body " * 40} for index in range(6)]
    try:
        register_memory(core.context, memory)
        provider = MockL3Plugin(records=records)
        register_l3(core.context, provider)
        core.publish_module_capabilities("memory")
        core.publish_module_capabilities(provider.module_id)
        runtime.begin_tool_result_turn(turn_id="many", scope_key="many")
        args = {"queries": ["many hits"], "limit": 6}
        if explicit_provider:
            args["provider_id"] = provider.provider_id
        result = runtime.invoke_direct_tool(new_tool_call(name="recall_memory", args=args, call_id="many-result"),
                        budget=ToolCallBudget(max_output_chars=500, preview_chars=300), turn_id="many")
        assert result.kind == "complete"
        content = Path(result.snapshot_refs[0].path).read_text(encoding="utf-8")
        for record in records:
            assert f"[{record['document_id']}]: {record['summary']}" in content
        payload = result.output
        assert payload["hit_count"] == len(payload["hits_preview"]) == 6
    finally:
        runtime.shutdown()
