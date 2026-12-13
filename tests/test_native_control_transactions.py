"""Native control leases protect the existing business compaction/maintenance owner."""
from __future__ import annotations

import asyncio

import pytest

from pal.control.runtime_contracts import ControlBusyError
from pal.core.core_events import MEMORY_SLEEP
from tests.legacy_host.native_bridge import NativeResidentBridge
from tests.legacy_host.native_control_transactions import NativeControlTransactions
from pal.memory import MemoryService
from pal.shared.maintenance import MaintenanceToken
from tests.test_compaction_fixtures import _settled_transcript
from tests.test_native_live_bridge import AsyncOwner, native_module, until  # noqa: F401
from tests.test_runtime_compaction import _valid_pal_payload
from tests.test_v3_n3_vertical_trace import CapturingTransport, _executor, _runtime


async def notify(_topic, _payload):
    return {}


@pytest.mark.parametrize("native_checkpoint", [False, True])
def test_native_context_change_runs_real_manual_compaction_and_guards_commit(native_module, native_checkpoint):
    if native_checkpoint and not getattr(native_module, "COMPACT_CHECKPOINT_ENABLED", False):
        pytest.skip("native semantic checkpoint required")
    async def run():
        memory=MemoryService()
        memory.l1_store.append(_settled_transcript('native manual prior'))
        memory.history_root.promote()
        runtime=_runtime(CapturingTransport([_valid_pal_payload('native manual installed')]))
        executor=_executor(memory,runtime)
        if native_checkpoint:
            from pal.llm.compaction_engine import CompactionEngine
            from pal.llm.native_compact_policy import bind_native_compaction_policy
            executor.compaction.engine = CompactionEngine(bind_native_compaction_policy(native_module), max_attempts=1, timeout_seconds=2)
        bridge=NativeResidentBridge(AsyncOwner())
        transactions=NativeControlTransactions(bridge,executor.context,executor,notify)
        try:
            claims=[]
            change=await transactions.begin_context_change('manual',claim=lambda:claims.append('claimed'))
            assert claims == ['claimed'] and change.current()
            assert bridge.snapshot()['control_hold']['kind']=='context_change'
            with pytest.raises(ControlBusyError):
                await transactions.idle_operation(lambda: None)
            result=await change.compact(target_input_budget=100_000,reserved_output_tokens=1024)
            assert result.success, result
            assert 'native manual installed' in repr(memory.history_root.left_messages())
            assert memory.history_root.last_run.phase.value=='committed'
            await change.commit(lambda: claims.append('committed'),guard=lambda: True)
            await transactions.cancel_context_change(reason='new configuration')
            assert not change.current()
            with pytest.raises(ValueError):
                await change.commit(lambda: claims.append('stale'),guard=lambda: True)
            assert (await change.compact()).status=='ticket_cancelled'
            await change.close()
            successor=await transactions.begin_context_change('model_switch')
            await change.close()  # idempotent old finally
            assert successor.current() and claims==['claimed','committed']
            await successor.close()
        finally:
            await transactions.close()
            assert (await asyncio.wait_for(bridge.close(),5))['clean']
            executor.context.execution_runtime.shutdown()
            runtime.close()
    asyncio.run(run())


def test_native_memory_maintenance_exact_token_and_meaningful_wakeup(native_module):
    async def run():
        memory=MemoryService(); runtime=_runtime(CapturingTransport([])); executor=_executor(memory,runtime)
        owner=AsyncOwner(); owner.generate_release.clear()
        bridge=NativeResidentBridge(owner)
        transactions=NativeControlTransactions(bridge,executor.context,executor,notify)
        observed=[]
        executor.context.core_event_bus.subscribe(MEMORY_SLEEP,lambda _,payload:observed.append(payload))
        try:
            token=await transactions.try_enter_memory_maintenance_async()
            assert token is not None
            transactions.begin_memory_sleep(token,component='dreaming')
            assert transactions.maintenance_token is token and transactions.maintenance_component=='dreaming'
            assert not await transactions.leave_memory_maintenance_async(MaintenanceToken())
            assert bridge.post_user('waiting','hello','binding')=='queued'
            await until(bridge,lambda s:s['pending_users']==1)
            assert not owner.opened.is_set()
            assert await transactions.leave_memory_maintenance_async(token)
            await asyncio.wait_for(owner.generating.wait(),5)
            assert [x['sleeping'] for x in observed]==[True,False]
            assert transactions.maintenance_token is None
            await until(bridge,lambda s:s['phase']=='running')
            # A refused claim is not itself a meaningful view revision;
            # the maintenance waiter should sleep until actual work changes.
            assert await transactions.try_enter_memory_maintenance_async() is None
            with pytest.raises(asyncio.TimeoutError):
                await asyncio.wait_for(transactions.wait_for_memory_maintenance_async(),0.025)
            owner.generate_release.set()
            await asyncio.wait_for(transactions.wait_for_memory_maintenance_async(),5)
            await asyncio.wait_for(owner.closed.wait(),5)
            await until(bridge,lambda s:s['phase']=='idle')
            assert await transactions.idle_operation(lambda: 'idle')=='idle'
            successor=await transactions.try_enter_memory_maintenance_async()
            assert successor is not None
            assert not await transactions.leave_memory_maintenance_async(token)
            assert await transactions.leave_memory_maintenance_async(successor)
        finally:
            owner.generate_release.set()
            if transactions.maintenance_token is not None:
                await transactions.leave_memory_maintenance_async(transactions.maintenance_token)
            await transactions.close()
            assert (await asyncio.wait_for(bridge.close(),5))['clean']
            executor.context.execution_runtime.shutdown(); runtime.close()
    asyncio.run(run())
