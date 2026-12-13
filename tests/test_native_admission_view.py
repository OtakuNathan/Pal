"""Read the published resident revision on wake and preserve the public snapshot."""
import asyncio
import json

import pytest

from tests.legacy_host.native_bridge import NativeResidentBridge
from tests.legacy_host.native_control_transactions import NativeControlTransactions
from tests.test_native_live_bridge import AsyncOwner, native_module, until  # noqa: F401


def test_typed_resident_view_and_revision(native_module, monkeypatch):
    if not getattr(native_module, "RESIDENT_VIEW_ENABLED", False):
        pytest.skip("requires typed resident views")
    async def run():
        owner = AsyncOwner()
        owner.generate_release.clear()
        bridge = NativeResidentBridge(owner)
        transport = bridge.transport
        def compare():
            # Each observation is an independently coherent read. Require
            # the same publication while comparing both external contracts.
            for _ in range(100):
                start = transport.admission_revision()
                a = transport.snapshot_value()
                old = json.loads(transport.snapshot_json())
                public = bridge.snapshot()
                if start == transport.admission_revision():
                    assert int(old["admission_revision"]) == start
                    assert a == old == public
                    return start
            pytest.fail("resident did not hold one publication across snapshot reads")

        async def check_barrier():
            with monkeypatch.context() as patch:
                patch.setattr(bridge, "snapshot", lambda: pytest.fail("wake encoded full resident view"))
                tx = NativeControlTransactions(bridge, None, None, None)
                try:
                    assert bridge.barrier("test-view", True) == "queued"
                    await asyncio.wait_for(tx.wait_for_memory_maintenance_async(), 5)
                finally:
                    await tx.close()
        try:
            await until(bridge, lambda view: view["phase"] == "idle" and int(view["admission_revision"]) > 0)
            initial = compare()
            await check_barrier()
            assert compare() > initial and bridge.snapshot()["barriers"] == ["test-view"]
            assert bridge.barrier("test-view", False) == "queued"
            await until(bridge, lambda view: not view["barriers"])
            decision = await bridge.controls.claim("idle_operation")
            assert decision.lease is not None
            assert bridge.snapshot()["control_hold"]["kind"] == "idle_operation"
            compare()
            assert await bridge.controls.release(decision.lease)
            assert bridge.post_user("view-test", "hello", "binding") == "queued"
            await asyncio.wait_for(owner.generating.wait(), 5)
            assert bridge.snapshot()["phase"] == "running"
            compare()
        finally:
            owner.generate_release.set()
            assert (await asyncio.wait_for(bridge.close(), 5))["clean"]
    asyncio.run(run())
