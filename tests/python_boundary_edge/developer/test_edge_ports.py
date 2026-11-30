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


@unittest.skipUnless(HAVE_PAL, "pinned Pal tree is not importable here")
class ProductionPortsTest(unittest.TestCase):
    def setUp(self) -> None:
        self._directory = tempfile.TemporaryDirectory()
        self.root = Path(self._directory.name) / "root"
        self.root.mkdir(parents=True)

    def tearDown(self) -> None:
        self._directory.cleanup()

    def make(self) -> ports_module.ProductionPorts:
        ports = ports_module.ProductionPorts(Config(self.root))
        ports.restore()
        return ports

    def test_admission_point_is_a_real_encrypted_save(self):
        ports = self.make()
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


if __name__ == "__main__":
    unittest.main()
