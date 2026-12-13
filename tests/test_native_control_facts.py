"""Cross-check native control observations at stable FF publications."""
import asyncio

import pytest

from tests.legacy_host.native_bridge import NativeLease, NativeResidentBridge
from tests.legacy_host.native_control_admission import NativeControlLease
from tests.legacy_host.native_control_view import Activity, Busy, ControlProbe, ControlStatus, legacy_probe
from tests.test_native_live_bridge import AsyncOwner, native_module, until  # noqa: F401


def test_control_facts_follow_published_view_without_snapshot(native_module, monkeypatch):
    if not getattr(native_module, "RESIDENT_CONTROL_FACTS_ENABLED", False):
        pytest.skip("requires the resident control observation ABI")

    async def run():
        owner = AsyncOwner()
        owner.generate_release.clear()
        owner.close_release.clear()
        bridge = NativeResidentBridge(owner)

        def check(activity, busy):
            view = bridge.snapshot()
            revision = int(view["admission_revision"])
            with monkeypatch.context() as patch:
                patch.setattr(bridge, "snapshot", lambda: pytest.fail("control query copied the full view"))
                status = bridge.control_status()
                assert status == ControlStatus.from_legacy(view)
                assert (status.activity, status.busy) == (activity, busy)
                for probe in ControlProbe:
                    assert bridge.control_probe(probe) is legacy_probe(view, probe)
                expected_owner = NativeLease.decode(view["owner"]) if view["owner"] is not None else None
                assert bridge.active_owner() == expected_owner
                hold = view["control_hold"]
                if hold is not None:
                    assert bridge.control_matches(NativeControlLease(**hold))
                for invalid in ("", "0", "01", "+1", " 1", "1x", str(2**64)):
                    assert not bridge.transport.control_matches(invalid, "context_change")
            assert bridge.view_change_key() == revision

        try:
            await until(bridge, lambda v: int(v["admission_revision"]) > 0)
            check(Activity.IDLE, Busy.NONE)
            for tag in (-1, 5, True, "0", 2**80):
                with pytest.raises((TypeError, ValueError, OverflowError)):
                    bridge.transport.control_probe(tag)
            hold = (await bridge.controls.claim("context_change")).lease
            assert hold is not None
            check(Activity.IDLE, Busy.MAINTENANCE)
            assert not bridge.transport.control_matches(hold.reference, "idle_operation")
            assert bridge.post_user("one", "hello", "route") == "queued"
            await until(bridge, lambda v: v["pending_users"] == 1)
            check(Activity.QUEUED, Busy.QUEUED)
            for barrier, activity in (("memory_maintenance", Activity.MAINTENANCE),
                                      ("quiescing-fixture", Activity.QUIESCING)):
                assert bridge.barrier(barrier, True) == "queued"
                await until(bridge, lambda v: barrier in v["barriers"])
                check(activity, Busy.QUEUED)
            for barrier in ("quiescing-fixture", "memory_maintenance"):
                assert bridge.barrier(barrier, False) == "queued"
                await until(bridge, lambda v: barrier not in v["barriers"])
            assert await bridge.controls.release(hold)
            await asyncio.wait_for(owner.generating.wait(), 5)
            assert not bridge.control_matches(hold)
            check(Activity.RUNNING, Busy.MAIN_TURN)
            side = (await bridge.controls.claim("temporary_turn")).lease
            assert side is not None
            check(Activity.RUNNING, Busy.MAIN_TURN)
            assert bridge.control_status().active_turns == 2
            assert not bridge.control_matches(side)
            owner.generate_release.set()
            await asyncio.wait_for(owner.closed.wait(), 5)
            check(Activity.FINALIZING, Busy.MAIN_TURN)
            owner.close_release.set()
            await until(bridge, lambda v: v["phase"] == "idle")
            check(Activity.SIDE_TURN, Busy.SIDE_TURN)
            assert await bridge.controls.release(side)
            check(Activity.IDLE, Busy.NONE)
        finally:
            owner.generate_release.set()
            owner.close_release.set()
            for lease in tuple(bridge.controls._leases):
                await bridge.controls.release(lease)
            assert (await asyncio.wait_for(bridge.close(), 5))["clean"]

    asyncio.run(run())
