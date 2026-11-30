"""Exact FF-owned exclusive holds, independent of mutable named barriers."""
from __future__ import annotations

import asyncio
import json
import os
from pathlib import Path
import subprocess
import sys

from pal.core.native_bridge import NativeResidentBridge
from pal.core.native_event_owner import NativeEventOwner
from pal.foundation import EventEnvelope
from pal.shared import EventKind
from tests.core_factory import build_context
from tests.test_native_live_bridge import AsyncOwner, native_module, until, observation  # noqa: F401
from tests.test_native_timers import read_until


def test_native_control_hold_blocks_turn_until_exact_release(native_module):
    async def run():
        owner = AsyncOwner()
        bridge = NativeResidentBridge(owner)
        try:
            first = (await bridge.controls.claim('context_change')).lease
            assert first is not None
            assert bridge.snapshot()['control_hold'] == {'reference': first.reference, 'kind': first.kind}
            # A legacy name toggle is not authority to release an exact hold.
            assert bridge.barrier('control:context_change', False) == 'queued'
            assert (await bridge.controls.claim('idle_operation')).reason == 'barrier'
            assert await bridge.offer_background_observation(observation()) is None
            assert bridge.post_user('waiting','hello','route') == 'queued'
            await until(bridge, lambda view: view['pending_users'] == 1)
            assert not owner.opened.is_set()
            assert bridge.transport.release_control(first.reference, 'memory_maintenance') == 'invalid'
            assert await bridge.controls.release(first)
            await asyncio.wait_for(owner.closed.wait(), 5)
            await until(bridge, lambda view: view['phase'] == 'idle')
            second = (await bridge.controls.claim('memory_maintenance')).lease
            assert second is not None and second.reference != first.reference
            assert not await bridge.controls.release(first)
            assert bridge.transport.release_control(first.reference, first.kind) == 'invalid'
            assert bridge.snapshot()['control_hold']['reference'] == second.reference
            assert await bridge.controls.release(second)
        finally:
            for lease in tuple(bridge.controls._leases):
                await bridge.controls.release(lease)
            assert (await asyncio.wait_for(bridge.close(),5))['clean']
    asyncio.run(run())


def test_native_control_cancelled_claim_and_shutdown_join(native_module):
    async def run():
        bridge=NativeResidentBridge(AsyncOwner())
        try:
            task=asyncio.create_task(bridge.controls.claim('idle_operation'))
            await asyncio.sleep(0)
            task.cancel()
            try:
                await task
            except asyncio.CancelledError:
                pass
            await until(bridge,lambda s:s['control_hold'] is None and not bridge.controls.pending)
            lease=(await bridge.controls.claim('memory_maintenance')).lease
            assert lease is not None
            closing=asyncio.create_task(bridge.close())
            await asyncio.sleep(0)
            assert not closing.done()
            assert (await bridge.controls.claim('context_change')).lease is None
            assert await bridge.controls.release(lease)
            assert (await asyncio.wait_for(closing,5))['clean']
        finally:
            for lease in tuple(bridge.controls._leases):
                await bridge.controls.release(lease)
            assert (await asyncio.wait_for(bridge.close(),5))['clean']
    asyncio.run(run())


def test_native_handler_claim_uses_current_owner_attempt_not_self_busy(native_module):
    async def run():
        context=build_context(); claimed=asyncio.Event(); released=asyncio.Event()
        class Handler:
            def can_handle(self, kind): return True
            async def handle(self, event, context):
                decision=await bridge.controls.claim('idle_operation')
                assert decision.lease is not None, decision
                claimed.set()
                await released.wait()
                assert await bridge.controls.release(decision.lease)
                return []
        context.event_handler_registry.register(EventKind.CONTROL_ACTION, Handler(), owner=None, module_id='fixture')
        async def prepare(envelope): return envelope
        event_owner=NativeEventOwner(context,prepare_user=prepare,submit_user=lambda _: 'queued')
        bridge=NativeResidentBridge(AsyncOwner(),event_owner=event_owner)
        try:
            assert bridge.post_event(EventEnvelope(event_kind=EventKind.CONTROL_ACTION,source_kind='fixture',payload={})) == 'queued'
            await asyncio.wait_for(claimed.wait(),5)
            assert (await bridge.controls.claim('idle_operation')).reason == 'barrier'
            released.set()
            await until(bridge,lambda s:s['control_hold'] is None and not s['owner_work_active'] and not s['source_scan_pending'])
        finally:
            released.set()
            assert (await asyncio.wait_for(bridge.close(),5))['clean']
            context.execution_runtime.shutdown()
    asyncio.run(run())


def test_native_control_claim_receipt_exposure_and_abandonment(native_module):
    session=native_module.LiveSession(1, 2, True, True)
    assert session.claim_control('1','context_change','0') == 'queued'
    assert session.release_control('1','context_change') == 'invalid'
    records=read_until(session,lambda x:any(n['type']=='control_claim' for n in x))
    assert any(n['type']=='control_claim' and n['status']=='claimed' for n in records)
    assert session.claim_control('1','context_change','0') == 'queued'
    records=read_until(session,lambda x:any(n['type']=='control_claim' for n in x))
    assert any(n['type']=='control_claim' and n['reason']=='stale' for n in records)
    session.request_stop()
    assert session.release_control('1','context_change') == 'queued'
    records=read_until(session,lambda x:any(n['type']=='stopped' for n in x))
    assert any(n['type']=='control_release' and n['status']=='released' for n in records)
    assert json.loads(session.join_json())['clean']
    # A vanished interpreter owner cannot be left holding the native loop.
    code='''
import select,json,gc
from _pal_native_resident import LiveSession
s=LiveSession(1, 1, True, True)
assert s.claim_control("1","idle_operation","0")=="queued"
while True:
 assert select.select([s.wake_fd()],[],[],3)[0]
 if any(n['type']=='control_claim' and n['status']=='claimed' for n in json.loads(s.drain_json())): break
del s
gc.collect()
print("joined")
'''
    result=subprocess.run([sys.executable,'-c',code], env={**os.environ, 'PYTHONPATH':str(Path(native_module.__file__).parent)+os.pathsep+os.environ.get('PYTHONPATH','')},capture_output=True,text=True,timeout=8)
    assert result.returncode == 0 and 'joined' in result.stdout, result.stdout+result.stderr


def test_native_reset_claim_holds_admission_until_active_turn_has_joined(native_module):
    async def run():
        business=AsyncOwner(); business.generate_release.clear(); business.close_release.clear()
        bridge=NativeResidentBridge(business)
        try:
            assert bridge.post_user('old','hello','binding')=='queued'
            await asyncio.wait_for(business.generating.wait(),5)
            reset=asyncio.create_task(bridge.controls.claim('reset'))
            await asyncio.wait_for(business.closed.wait(),5)
            assert not reset.done()
            assert bridge.snapshot()['control_hold']['kind']=='reset'
            assert bridge.post_user('next','next','binding')=='queued'
            business.close_release.set()
            lease=(await asyncio.wait_for(reset,5)).lease
            assert lease is not None and bridge.snapshot()['phase']=='idle'
            assert [args[0] for op,args in business.operations if op=='open']==['old']
            business.generate_release.set()
            assert await bridge.controls.release(lease,reset_committed=True)
            await until(bridge,lambda s:s['phase']=='idle' and not s['pending_users'] and len([x for x in business.operations if x[0]=='close_turn'])==2)
            assert [args[0] for op,args in business.operations if op=='open']==['old','next']
        finally:
            business.generate_release.set(); business.close_release.set()
            for lease in tuple(bridge.controls._leases): await bridge.controls.release(lease)
            assert (await asyncio.wait_for(bridge.close(),5))['clean']
    asyncio.run(run())


def test_native_reset_timeout_withdraws_pending_hold_without_claiming_memory(native_module):
    async def run():
        business=AsyncOwner(); business.generate_release.clear(); business.close_release.clear()
        bridge=NativeResidentBridge(business)
        try:
            assert bridge.post_user('old','hello','binding')=='queued'
            await asyncio.wait_for(business.generating.wait(),5)
            reset=asyncio.create_task(bridge.controls.claim('reset'))
            await asyncio.wait_for(business.closed.wait(),5)
            reset.cancel()
            try: await reset
            except asyncio.CancelledError: pass
            await until(bridge,lambda s:s['control_hold'] is None and not bridge.controls.pending)
            assert bridge.snapshot()['phase']=='finalizing'
            business.close_release.set()
            await until(bridge,lambda s:s['phase']=='idle')
        finally:
            business.generate_release.set(); business.close_release.set()
            assert (await asyncio.wait_for(bridge.close(),5))['clean']
    asyncio.run(run())


def test_native_temporary_slot_is_independent_of_main_turn_and_excludes_reset(native_module):
    async def run():
        business=AsyncOwner(); business.generate_release.clear()
        bridge=NativeResidentBridge(business)
        try:
            assert bridge.post_user('main','hello','route')=='queued'
            await asyncio.wait_for(business.generating.wait(),5)
            temporary=(await bridge.controls.claim('temporary_turn')).lease
            assert temporary is not None
            assert bridge.snapshot()['phase']=='running' and bridge.snapshot()['temporary_hold']['reference']==temporary.reference
            assert (await bridge.controls.claim('temporary_turn')).reason=='owner_busy'
            assert (await bridge.controls.claim('reset')).reason=='owner_busy'
            business.generate_release.set()
            await asyncio.wait_for(business.closed.wait(),5)
            await until(bridge,lambda s:s['phase']=='idle')
            assert (await bridge.controls.claim('memory_maintenance')).reason=='owner_busy'
            assert bridge.post_user('next','user','route')=='queued'
            await until(bridge,lambda s:s['phase']=='idle' and len([op for op,_ in business.operations if op=='close_turn'])==2)
            assert await bridge.controls.release(temporary)
            assert bridge.snapshot()['temporary_hold'] is None
        finally:
            business.generate_release.set()
            for lease in tuple(bridge.controls._leases): await bridge.controls.release(lease)
            assert (await asyncio.wait_for(bridge.close(),5))['clean']
    asyncio.run(run())
