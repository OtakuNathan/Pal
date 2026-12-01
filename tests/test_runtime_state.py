from __future__ import annotations

import asyncio
import copy
import tempfile
import unittest
from dataclasses import dataclass
from pathlib import Path

from pal.core.module_registry import ModuleHandle, ModuleRegistry
from pal.core.runtime_state import (
    RuntimeSnapshotCoordinator,
    RuntimeSnapshotIdentity,
)
from pal.execution.runtime import ExecutionRuntime
from pal.execution.runtime_state import ExecutionRuntimeStatePort
from pal.llm.ir import LLMMessageIR, MessageRole, MessageState, ReasoningPartIR, TextPartIR
from pal.memory.runtime_state import MemoryRuntimeStatePort
from pal.memory.service import MemoryService
from pal.shared.tool_protocol import ToolCallIR, ToolResultIR


@dataclass
class _RecordingPort:
    module_id: str
    state_order: int
    events: list[str]
    schema_version: str = "1"
    readable_schema_versions = ("1",)

    def snapshot_state(self):
        self.events.append(f"snapshot:{self.module_id}")
        return {"value": self.module_id}

    def prepare_restore_state(self, payload):
        self.events.append(f"prepare:{self.module_id}:{payload['value']}")
        return dict(payload)

    def install_prepared_state(self, prepared):
        self.events.append(f"install:{self.module_id}:{prepared['value']}")

    def finish_restore_state(self, ports):
        pass

    def reset_state(self, reason):
        self.events.append(f"reset:{self.module_id}:{reason}")


class RuntimeStateTests(unittest.TestCase):
    def test_coordinator_rejects_duplicate_runtime_state_port_ids(self) -> None:
        events: list[str] = []
        registry = ModuleRegistry()
        for handle_id in ("first", "second"):
            registry.register(
                ModuleHandle(
                    module_id=handle_id,
                    tier="test",
                    runtime_state_port=_RecordingPort("shared", 100, events),
                )
            )

        with self.assertRaisesRegex(
            ValueError,
            "duplicate runtime-state port module_id: shared",
        ):
            asyncio.run(
                RuntimeSnapshotCoordinator(registry).snapshot(
                    RuntimeSnapshotIdentity(
                        logical_coroutine_id="role-1",
                        workflow_id="wf-1",
                        stage_key="module:a",
                        sequence=1,
                        producer_fencing_token=1,
                        runtime_spec_hash="spec-1",
                    )
                )
            )

    def test_coordinator_orders_snapshot_restore_and_reverse_reset(self) -> None:
        events: list[str] = []
        registry = ModuleRegistry()
        for module_id, order in (("execution", 200), ("memory", 100)):
            registry.register(
                ModuleHandle(
                    module_id=module_id,
                    tier="test",
                    runtime_state_port=_RecordingPort(module_id, order, events),
                )
            )
        identity = RuntimeSnapshotIdentity(
            logical_coroutine_id="role-1",
            workflow_id="wf-1",
            stage_key="module:a",
            sequence=2,
            producer_fencing_token=3,
            runtime_spec_hash="spec-1",
        )
        coordinator = RuntimeSnapshotCoordinator(registry)
        snapshot = asyncio.run(coordinator.snapshot(identity))
        asyncio.run(coordinator.restore(snapshot, expected_identity=identity))
        asyncio.run(coordinator.reset("triage"))
        self.assertEqual(
            events,
            [
                "snapshot:memory",
                "snapshot:execution",
                "prepare:memory:memory",
                "prepare:execution:execution",
                "install:memory:memory",
                "install:execution:execution",
                "reset:execution:triage",
                "reset:memory:triage",
            ],
        )

    def test_memory_restore_drops_unmatched_protocol_and_in_progress_reasoning(self) -> None:
        service = MemoryService()
        service.begin_l1_turn("turn-1", user_text="work")
        service.upsert_l1_assistant(
            "turn-1",
            LLMMessageIR(
                role=MessageRole.ASSISTANT,
                state=MessageState.IN_PROGRESS,
                parts=(
                    ReasoningPartIR("unfinished private reasoning"),
                    TextPartIR("working"),
                    ToolCallIR(call_id="orphan", name="read_file", args={}),
                ),
            ),
        )
        payload = dict(MemoryRuntimeStatePort(service).snapshot_state())
        restored = MemoryService()
        memory_port = MemoryRuntimeStatePort(restored)
        memory_port.install_prepared_state(memory_port.prepare_restore_state(payload))
        turn = restored.l1_store.turns.turns[0]
        self.assertEqual(turn.state.value, "interrupted")
        self.assertNotIn("unfinished private reasoning", repr(turn.messages))
        self.assertFalse(
            any(
                isinstance(part, (ToolCallIR, ToolResultIR))
                for message in turn.messages
                for part in message.parts
            )
        )

    def test_memory_restore_preserves_legacy_closed_turn_result(self) -> None:
        service = MemoryService()
        service.begin_l1_turn("turn-legacy", user_text="inspect")
        service.upsert_l1_assistant(
            "turn-legacy",
            LLMMessageIR(
                role=MessageRole.ASSISTANT,
                parts=(
                    ReasoningPartIR("legacy transient reasoning"),
                    TextPartIR("checking"),
                    ToolCallIR(call_id="read-1", name="read_file", args={}),
                ),
            ),
        )
        service.append_l1_tool_result(
            "turn-legacy",
            ToolResultIR(
                call_id="read-1",
                name="read_file",
                content="legacy full file result",
            ),
        )
        payload = copy.deepcopy(MemoryRuntimeStatePort(service).snapshot_state())
        payload["l1_turns"][0]["state"] = "settled"

        restored = MemoryService()
        port = MemoryRuntimeStatePort(restored)
        port.install_prepared_state(port.prepare_restore_state(payload))

        turn = restored.l1_store.turns.get("turn-legacy")
        self.assertEqual(turn.state.value, "settled")
        self.assertIn("legacy transient reasoning", repr(turn.messages))
        results = [
            part
            for message in turn.messages
            for part in message.parts
            if isinstance(part, ToolResultIR)
        ]
        self.assertEqual(len(results), 1)
        self.assertEqual(results[0].content, "legacy full file result")

    def test_execution_restore_preserves_context_and_reset_retires_it(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            source = ExecutionRuntime(runtime_root=Path(tmp))
            restored = ExecutionRuntime(runtime_root=Path(tmp))
            try:
                context = source.begin_tool_result_turn(
                    turn_id="turn-1", scope_key="role-1", input_id="input-1",
                )
                payload = dict(ExecutionRuntimeStatePort(source).snapshot_state())
                port = ExecutionRuntimeStatePort(restored)
                port.install_prepared_state(port.prepare_restore_state(payload))
                self.assertEqual(restored.execution_sessions.snapshot_contexts()["turn-1"], context)
                port.reset_state("soft_reset")
                self.assertEqual(restored.execution_sessions.snapshot_contexts(), {})
                self.assertEqual(restored.logical_state.snapshot_state(), {"sessions": {}})
            finally:
                source.shutdown()
                restored.shutdown()

    def test_execution_restore_rejects_unowned_turn_context(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            runtime = ExecutionRuntime(runtime_root=Path(tmp))
            try:
                runtime.begin_tool_result_turn(
                    turn_id="turn-1", scope_key="role-1", input_id="input-1",
                )
                port = ExecutionRuntimeStatePort(runtime)
                payload = dict(port.snapshot_state())
                payload["turn_contexts"]["turn-1"]["execution_lifetime_id"] = "missing-role"
                with self.assertRaisesRegex(ValueError, "owning lifetime"):
                    port.prepare_restore_state(payload)
            finally:
                runtime.shutdown()


if __name__ == "__main__":
    unittest.main()
