"""Developer test for the edge's narrow production composition (real Pal owners).

Runs the encrypted journal/checkpoint pair, the memory snapshot port and the local
outbox against a private temporary root. No network, no live runtime root, no second
writer. Skips when the pinned Pal tree is not importable in this environment.
"""

from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

EDGE = Path(__file__).resolve().parents[3] / "experiments" / "native_core" / "edge"
sys.path.insert(0, str(EDGE))

try:  # the production owners live in the pinned Pal tree
    import pal.memory.service as _pal_memory  # noqa: F401

    HAVE_PAL = True
except Exception:  # noqa: BLE001 - absence is reported as a skip, never a pass
    HAVE_PAL = False

import pal_native_edge_ports as ports_module  # noqa: E402


class Config:
    def __init__(self, root: Path) -> None:
        self.recovery_root = root
        self.script = "ordinary"
        self.wire = "openai_completion"
        self.corpus_sha256 = "a" * 64
        self.resume = False
        self.capacity = 8


@unittest.skipUnless(HAVE_PAL, "pinned Pal tree is not importable here")
class ProductionPortsTest(unittest.TestCase):
    def setUp(self) -> None:
        self._directory = tempfile.TemporaryDirectory()
        self.addCleanup(self._directory.cleanup)
        self.root = Path(self._directory.name) / "root"
        self.root.mkdir(parents=True)

    def make(self) -> ports_module.ProductionPorts:
        ports = ports_module.ProductionPorts(Config(self.root))
        self.addCleanup(ports.shutdown)
        ports.restore()
        return ports

    def test_admission_point_is_a_real_encrypted_save(self):
        ports = ports_module.ProductionPorts(Config(self.root))
        self.addCleanup(ports.shutdown)
        self.assertFalse(ports.restore(), "a fresh root has no restored history")
        self.assertEqual(ports.checkpoint("admission"), "saved")
        files = [path for path in self.root.rglob("*") if path.is_file()]
        self.assertTrue(files, "a confirmed save must leave encrypted state on disk")

    def test_l1_turn_and_clean_close_restore_into_a_fresh_owner(self):
        ports = self.make()
        ports.checkpoint("admission")
        ports.begin_turn("turn:1", "msg:1", "hello", "binding:1")
        self.assertEqual(len(ports.history_snapshot()), 1)
        self.assertEqual(ports.close_turn("turn:1", "completed", "done"), "closed")
        self.assertEqual(ports.checkpoint("clean_shutdown"), "saved")
        del ports

        restored = self.make()
        turns = restored.history_snapshot()
        self.assertEqual(len(turns), 1)
        self.assertEqual(turns[0]["turn_id"], "turn:1")

    def test_restart_requires_the_same_fixture_point(self):
        from pal.llm.ir import LLMMessageIR, MessageRole
        from pal.shared.tool_protocol import ToolCallIR, ToolResultIR

        config = Config(self.root)
        config.resume = True
        with self.assertRaisesRegex(ports_module.PortUnavailable, "no recoverable"):
            ports_module.ProductionPorts(config).restore()
        ports = self.make()
        ports.begin_turn("turn:1", "msg:1", "hello", "binding:1")
        self.assertEqual(ports.checkpoint("admission"), "saved")
        call = ToolCallIR("call_1", "note_read", {"name": "alpha"})
        ports.memory.upsert_l1_assistant(
            "turn:1", LLMMessageIR(role=MessageRole.ASSISTANT, parts=(call,)),
        )
        # This is a journal fixture, not an execution assignment. Real native
        # Invoke goes through the mounted Execution capability and its receipt.
        ports.memory.append_l1_tool_result("turn:1", ToolResultIR(
            call_id="call_1", name="note_read", content="offline note alpha", ok=True))
        self.assertEqual(ports.checkpoint("round"), "saved")
        self.assertTrue(ports.journal.path.stat().st_size, "the tool pair is in the delta")
        del ports
        config.corpus_sha256 = "b" * 64
        with self.assertRaisesRegex(ports_module.PortUnavailable, "does not belong"):
            ports_module.ProductionPorts(config).restore()
        config.corpus_sha256 = "a" * 64
        resumed = ports_module.ProductionPorts(config)
        self.addCleanup(resumed.shutdown)
        self.assertTrue(resumed.restore())
        turn, = resumed.history_snapshot()
        self.assertEqual(turn["state"], "interrupted")
        tool_parts = [part for message in turn["messages"] for part in message["parts"]
                      if "call_id" in part]
        self.assertEqual([(part["kind"], part["call_id"]) for part in tool_parts],
                         [("tool_call", "call_1"), ("tool_result", "call_1")])
        self.assertEqual(resumed.checkpoint("clean_shutdown"), "saved")
        del resumed
        next_owner = self.make()
        self.assertEqual(next_owner.history_snapshot(), [turn])

    def test_interjection_ack_stays_on_its_source_binding(self):
        ports = self.make()
        ports.begin_turn("turn:1", "msg:1", "hello", "binding:1")
        prefix = [
            {"message_id": "msg:2", "text": "same scope", "binding": "binding:1"},
            {"message_id": "msg:3", "text": "other scope", "binding": "binding:2"},
        ]
        self.assertEqual(ports.append_interjections("turn:1", prefix), 2)
        ports.queue_reply("turn:1", ports._store_text("final answer"), "terminal")
        ack, final = ports.outbox.outbox
        self.assertEqual(ack.endpoint.binding_key, "binding:2")
        self.assertEqual(ack.response_handle.reply_target, {"message_id": "msg:3"})
        self.assertIn("active conversation", ack.text)
        self.assertEqual(final.endpoint.binding_key, "binding:1")
        self.assertEqual(final.response_handle.reply_target, {"message_id": "msg:1"})
        self.assertEqual(final.text, "final answer")
        self.assertEqual(ports.deliveries, [])
        self.assertNotIn(ack.text, str(ports.history_snapshot()))

    def test_interjection_never_acknowledges_a_failed_append(self):
        from unittest.mock import patch

        ports = self.make()
        ports.begin_turn("turn:1", "msg:1", "hello", "binding:1")
        prefix = [{"message_id": "msg:2", "text": "later", "binding": "binding:2"}]
        with patch.object(ports.memory, "append_l1_user", side_effect=RuntimeError("refused")):
            with self.assertRaisesRegex(RuntimeError, "refused"):
                ports.append_interjections("turn:1", prefix)
        self.assertFalse(ports.outbox.outbox)

    def test_secondary_failure_keeps_committed_input_and_opening_reply(self):
        from unittest.mock import patch

        ports = self.make()
        ports.begin_turn("turn:1", "msg:1", "hello", "binding:1")
        prefix = [{"message_id": "msg:2", "text": "later", "binding": "binding:2"}]
        with patch.object(ports.outbox, "queue_reply", side_effect=RuntimeError("unavailable")):
            self.assertEqual(ports.append_interjections("turn:1", prefix), 1)
        self.assertEqual(ports.diagnostics[-1], {
            "turn": "turn:1", "interjection": "msg:2", "error": "unavailable",
        })
        messages = ports.history_snapshot()[0]["messages"]
        self.assertEqual([m["message_id"] for m in messages].count("msg:2"), 1)
        ports.queue_reply("turn:1", ports._store_text("done"), "terminal")
        final, = ports.outbox.outbox
        self.assertEqual(final.endpoint.binding_key, "binding:1")

    def test_outbox_receipt_is_local_acceptance_only(self):
        ports = self.make()
        ports.begin_turn("turn:1", "msg:1", "hello", "binding:1")
        handle = ports._store_text("hi")
        reply_id = ports.queue_reply("turn:1", handle, "terminal")
        self.assertTrue(reply_id)
        self.assertEqual(ports.deliveries, [])
        ports.dispatch_delivery(reply_id, {"stage": "failed", "detail": {}})
        # A remote failure is a delivery diagnostic, not a second local settlement.
        self.assertEqual(ports.deliveries[0][1]["stage"], "failed")

    def test_reply_without_an_opening_binding_is_refused(self):
        ports = self.make()
        handle = ports._store_text("hi")
        with self.assertRaises(ports_module.PortUnavailable):
            ports.queue_reply("turn:missing", handle, "terminal")

    def test_preflight_returns_typed_advice_from_the_production_compile(self):
        ports = self.make()
        ports.begin_turn("turn:1", "msg:1", "hello", "binding:1")
        self.assertIn(ports.preflight(), ("prepared", "needs_compaction"))

    def test_generate_and_accept_require_a_real_staged_draft(self):
        ports = self.make()
        ports.begin_turn("turn:1", "msg:1", "hello", "binding:1")
        # No offline model stream was consumed, so there is no draft to publish.
        with self.assertRaises(ports_module.PortUnavailable):
            ports.accept("1", "turn:1", 1)
        with self.assertRaises(Exception):
            ports.generate("turn:1", 1, [])

    def test_session_scoped_handles_never_alias_between_kinds(self):
        ports = self.make()
        ports.begin_turn("turn:1", "msg:1", "hello", "binding:1")
        first = ports._next_handle()
        second = ports._next_handle()
        self.assertNotEqual(first, second)

    def test_background_reference_preserves_original_observation_and_delivery(self):
        from pal.control.runtime_contracts import BackgroundObservation
        from pal.foundation import EventEnvelope
        from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
        from pal.shared.agent_io import EndpointConfig, ResponseHandle, TurnDeliveryBinding

        ports = self.make()
        event = EventEnvelope(event_kind="packages.job.completed", source_kind="packages",
            event_id="package:job:completed", payload=LLMMessageIR(
                role=MessageRole.USER, parts=(TextPartIR("internal completion observation"),),
                message_id="package:job:completed", semantic_kind="runtime_context_artifact",
                metadata={"opening_turn_id": "initiating-turn"}))
        binding = TurnDeliveryBinding(
            endpoint=EndpointConfig(endpoint_id="endpoint-real", channel_kind="fixture", binding_key="binding-original"),
            response_handle=ResponseHandle(endpoint_id="endpoint-real", reply_target={"message_id": "original-message"}),
            control_scope_key="initiating-scope", correlation_id="original-correlation")
        reference = ports.register_background(BackgroundObservation(event, binding, "initiating-turn"))
        self.assertEqual(ports.history_snapshot(), [])
        self.assertFalse(ports.begin_background_turn("wrong-turn", reference))
        self.assertTrue(ports.begin_background_turn(event.event_id, reference))
        self.assertFalse(ports.begin_background_turn(event.event_id, reference))
        self.assertFalse(ports.discard_background(reference))
        context = ports._round_host().turn
        self.assertEqual(context.delivery_binding, binding)
        self.assertEqual(context.correlation_id, "initiating-turn")
        self.assertFalse(hasattr(context, "program"))
        turn = ports.memory.active_l1_turn(event.event_id)
        self.assertEqual(turn.messages[0].semantic_kind, "runtime_context_artifact")
        self.assertEqual(turn.messages[0].metadata["opening_turn_id"], "initiating-turn")
        text = ports._store_text("done")
        self.assertEqual(ports.reply_payload(event.event_id, text), ("binding-original", "done"))
        self.assertTrue(ports.queue_reply(event.event_id, text, "terminal"))
        queued = ports.outbox.outbox[-1]
        self.assertEqual(queued.endpoint, binding.endpoint)
        self.assertEqual(queued.response_handle, binding.response_handle)

    def test_background_reference_registry_is_bounded_and_refusal_releases_it(self):
        from pal.control.runtime_contracts import BackgroundObservation
        from pal.foundation import EventEnvelope
        from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR

        config = Config(self.root)
        config.capacity = 1
        ports = ports_module.ProductionPorts(config)
        self.addCleanup(ports.shutdown)
        event = EventEnvelope(event_kind="package.done", source_kind="packages", event_id="bg",
            payload=LLMMessageIR(role=MessageRole.USER, parts=(TextPartIR("result"),),
                semantic_kind="runtime_context_artifact"))
        binding = ports._envelope("bg", "binding")
        observation = BackgroundObservation(event, binding, "initiating-turn")
        first = ports.register_background(observation)
        with self.assertRaisesRegex(ports_module.PortUnavailable, "registry is full"):
            ports.register_background(observation)
        self.assertTrue(ports.discard_background(first))
        second = ports.register_background(observation)
        self.assertGreater(second, first)
        self.assertEqual(ports.history_snapshot(), [])


if __name__ == "__main__":
    unittest.main()
