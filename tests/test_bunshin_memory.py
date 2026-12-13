from __future__ import annotations
from pal.shared.ports import PortRegistry
from tests.core_factory import build_context


from tests.turn_fakes import continuation as make_continuation

from pal.shared.tool_protocol import ToolCallIR, ToolResultIR, new_tool_call

import asyncio
import shutil
import tempfile
import unittest
import json
from dataclasses import replace
from pathlib import Path
from types import SimpleNamespace

from pal.llm.compaction_engine import CompactionClockKind, CompactionSnapshot
from pal.core.main_context import MainContext
from pal.core.module_registry import ModuleHandle, ModuleRegistry
from pal.core.runtime_state import RuntimeSnapshotCoordinator, RuntimeSnapshotIdentity
from tests.legacy_host.turn_executor import TurnExecutor
from pal.execution.runtime import ExecutionRuntime
from pal.llm import (
    GenerationPolicyIR,
    LLMRequestIR,
    generation_result_from_values,
)
from pal.llm.ir import LLMMessageIR, MessageRole, ReasoningPartIR, TextPartIR
from pal.memory import (
    L3ProviderSelector,
    L1MessageKind,
    L1TranscriptMessage,
    MemoryCommitRequest,
    MemoryPackRequest,
    MemoryQuery,
    MemoryService,
)
from pal.memory.prompt import MemoryPromptFragmentProvider
from pal.bunshin.prompt_adapter import BunshinPromptFragmentProvider
from pal.memory.runtime_state import MemoryRuntimeStatePort
from pal.bunshin.compact import (
    BunshinCompactionPolicy,
)
from pal.bunshin.checkpoint import (
    open_agent_session_checkpoint,
    seal_agent_session_checkpoint,
)
from pal.bunshin.scoped_execution import BunshinScopedExecutionRuntime
from pal.plugins.l3 import MockL3Plugin
from pal.shared import (
    LLMFinishReason,
    BunshinInvocationPack,
    PromptAssemblyContext,
    RuntimeStatus,
)
from pal.core.turns import EffectResult


async def _noop_write_event(_event):
    return None


async def _noop_read_decision(_timeout):
    return None


class BunshinMemoryIntegrationTests(unittest.TestCase):
    def _runner(self) -> BunshinRunner:
        runtime_root = Path(tempfile.mkdtemp(prefix="pal_bunshin_memory_"))
        self.addCleanup(shutil.rmtree, runtime_root, True)
        return BunshinRunner(
            runtime_root=runtime_root,
            pack=BunshinInvocationPack(
                invocation_id="memory-invocation",
                goal="Use prior project knowledge.",
            ),
            bunshin_id="memory-bunshin",
            run_id="memory-run",
            write_event=_noop_write_event,
            read_decision=_noop_read_decision,
        )

    @staticmethod
    def _memory_service(*records: dict[str, object]) -> tuple[MemoryService, MockL3Plugin]:
        provider = MockL3Plugin(provider_id="shared_l3", records=[dict(item) for item in records])
        service = MemoryService(
            l3_selector=L3ProviderSelector(
                resolver=lambda _provider_id: provider,
                active_provider_id=provider.provider_id,
            )
        )
        provider.service = service
        return service, provider





    @staticmethod
    def _turn_executor(context: MainContext, *, canonical_prompt) -> TurnExecutor:
        return TurnExecutor(
            context,
            SimpleNamespace(diagnostics=[]),
            SimpleNamespace(),
            build_canonical_prompt=canonical_prompt,
            debug_log_prompt=lambda *args, **kwargs: None,
            debug_log_outcome=lambda *args, **kwargs: None,
            debug_log_reply=lambda *args, **kwargs: None,
            build_llm_tool_contracts=lambda: [],
            handle_failure_async=lambda *args, **kwargs: None,
            render_failure_feedback_text=lambda value: str(value),
            should_enter_failure_flow_for_tool_result=lambda value: False,
        )



    def test_bunshin_settlement_preserves_result_owned_authority(self) -> None:
        base_runtime = ExecutionRuntime()
        retired: list[dict[str, object]] = []

        def record_retirement(**kwargs):
            retired.append(dict(kwargs))
            return tuple(kwargs.get("result_ids") or ())

        base_runtime.retire_tool_results = record_retirement
        scoped_runtime = BunshinScopedExecutionRuntime(
            base_runtime,
            [],
            workspace={"run_id": "memory-run"},
        )
        service, _provider = self._memory_service()
        turn_id = "memory-run:invocation:input"
        call = new_tool_call(name="read_file", args={"file_path": "README.md"}, call_id="read-1")
        service.begin_l1_turn(turn_id, user_text="read the file")
        service.upsert_l1_assistant(
            turn_id,
            LLMMessageIR(
                role=MessageRole.ASSISTANT,
                parts=(call,),
            ),
        )
        service.append_l1_tool_result(
            turn_id,
            ToolResultIR(
                call_id=call.call_id,
                name=call.name,
                content="file contents",
            ),
        )
        context = build_context(
            execution_runtime=scoped_runtime,
            port_registry=PortRegistry({"memory:memory": service}),
        )
        executor = self._turn_executor(
            context,
            canonical_prompt=lambda *_args, **_kwargs: None,
        )

        asyncio.run(
            executor.schedule_post_turn_commit_async(
                SimpleNamespace(commit_payload=make_continuation(turn_id=turn_id))
            )
        )

        self.assertEqual(retired, [])
        settled = service.l1_store.turns.get(turn_id)
        self.assertEqual(str(settled.state), "settled")
        results = [
            part
            for message in settled.messages
            for part in message.parts
            if isinstance(part, ToolResultIR)
        ]
        self.assertEqual(len(results), 1)
        self.assertEqual(results[0].content, "file contents")


    def test_bunshin_snapshots_survive_tool_clock_advancement(self):
        base = ExecutionRuntime()
        scoped = BunshinScopedExecutionRuntime(base, [], workspace={"run_id": "memory-run"})
        turn_id = "memory-run:input"
        scoped.begin_tool_result_turn(turn_id=turn_id, scope_key="bunshin:memory-run", input_id="input")
        ref = base.result_snapshots.capture("full result", call_id="c", lifetime="bunshin:memory-run")
        for i in range(20):
            scoped.advance_tool_result_clock(turn_id=turn_id, clock_id=f"tool:{i}", retention_steps=5)
        self.assertEqual(Path(ref.path).read_text(), "full result")
        base.shutdown()


    def test_active_input_is_filtered_from_l1_prompt_projection_only(self) -> None:
        service, _provider = self._memory_service()
        service.commit_l1(
            MemoryCommitRequest(
                turn_id="memory-run",
                transcript=[
                    L1TranscriptMessage(
                        role="user",
                        content="prior input remains visible",
                        kind=L1MessageKind.USER_REQUEST,
                        payload={"_pal_input_id": "prior"},
                    ),
                    L1TranscriptMessage(
                        role="user",
                        content="current input is supplied by the turn",
                        kind=L1MessageKind.USER_REQUEST,
                        payload={"_pal_input_id": "current"},
                    ),
                ],
            )
        )

        pack = service.build_pack(
            MemoryPackRequest(
                turn_kind="bunshin",
                work_order_id="memory-invocation",
                active_input_id="current",
            )
        )

        self.assertEqual(
            [message.content for message in pack.l1_recent_context],
            ["prior input remains visible"],
        )
        self.assertEqual(
            service.l1_store.items[0][1].content,
            "current input is supplied by the turn",
        )















def test_role_keeps_only_live_l3_references_and_native_restore_retires_the_old_cache():
    import pytest
    from pal.memory.contracts import L2Entry, MemoryPackRequest
    from pal.memory.runtime_state import MemoryRuntimeStatePort
    from pal.memory.service import MemoryService
    from pal.memory.turn_ir import L1TurnIR, L1TurnState
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR

    entry = L2Entry("row", "case", "project", "old title", "old body", source_ref="case:7")
    legacy = MemoryService()
    legacy.l1_store.turns.append(L1TurnIR("keep", (LLMMessageIR(MessageRole.USER, (TextPartIR("live L1"),)),), L1TurnState.SETTLED))
    legacy.project_l3_entries([entry], touch=True)
    prior = MemoryRuntimeStatePort(legacy).snapshot_state()
    assert prior["l2_entries"] and prior["l2_heat"]

    native = MemoryService(l2_store=None)
    port = MemoryRuntimeStatePort(native)
    port.install_prepared_state(port.prepare_restore_state(prior))
    assert native.l1_store.turns.get("keep").messages[0].text == "live L1"
    assert native.borrow_context().l2_store is None
    native.project_l3_entries([entry], touch=True)
    assert native.l2_entries() == () and native.build_pack(MemoryPackRequest()).l2_working_memory == []
    saved = port.snapshot_state()
    assert set(saved).isdisjoint({"l2_entries", "l2_heat", "l2_top_of_mind_refs"})
    legacy_port = MemoryRuntimeStatePort(legacy)
    legacy_port.install_prepared_state(legacy_port.prepare_restore_state(saved))
    assert legacy.l2_entries() == () and legacy.l1_store.turns.get("keep").messages[0].text == "live L1"

    role = MemoryService(l2_store=None, role_recall_refs={})
    role.record_l3_recall([entry, entry], [{}, {}])
    assert role.result_memory_refs() == ["case:7"] and role.l2_entries() == ()
    role_port = MemoryRuntimeStatePort(role)
    role_saved = role_port.snapshot_state()
    assert role_saved["role_recall_refs"] == {"row": "case:7"} and "l2_entries" not in role_saved
    for snapshot in (role_saved, prior):
        role.soft_reset()
        role_port.install_prepared_state(role_port.prepare_restore_state(snapshot))
        assert role.result_memory_refs() == ["case:7"]
    corrupted = {**role_saved, "role_recall_refs": {"row": ["case:7"]}}
    with pytest.raises(ValueError, match="role recall references"):
        role_port.prepare_restore_state(corrupted)
    with pytest.raises(RuntimeError, match="L2 working memory"):
        native.upsert_l2_entries([entry], touch=True)
    role.remove_projected_entries(["row"])
    assert role.result_memory_refs() == []
    role.project_l3_entries([entry], touch=True)
    role.soft_reset()
    assert role.result_memory_refs() == []
