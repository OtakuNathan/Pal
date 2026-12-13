"""C++ owns the finite compaction policy, not the Python business adapter."""
from __future__ import annotations

import asyncio

from tests.legacy_host.native_bridge import NativeResidentBridge, NativeLease
from tests.test_native_live_bridge import AsyncOwner, native_module, until  # noqa: F401


def advice():
    return dict(status="ok", advice="needs_compaction", target_input_budget=8192, reserved_output_tokens=1024)


def test_native_compaction_policy_preflight_and_provider_attempt_limit(native_module):
    class Owner(AsyncOwner):
        def __init__(self):
            super().__init__()
            self.preflights = 0
            self.compacts = []
        async def execute_effect(self, op, args):
            if op == 'preflight':
                self.operations.append((op,args))
                self.preflights += 1
                return advice() if self.preflights != 2 else dict(status='ok', advice='prepared')
            if op == 'generate':
                self.operations.append((op,args))
                return advice()
            if op == 'compact':
                self.operations.append((op,args))
                self.compacts.append(args[3:])
                return dict(status='ok',kind='refused',text='101') if args[-1] else dict(status='ok',kind='installed')
            return await super().execute_effect(op,args)
    async def run():
        owner = Owner()
        bridge = NativeResidentBridge(owner)
        try:
            assert bridge.post_user('chat','hello','binding') == 'queued'
            await asyncio.wait_for(owner.closed.wait(),5)
            await until(bridge,lambda s:s['phase']=='idle')
            assert owner.compacts == [[1,8192,1024,False],[2,8192,1024,False],
                                      [2,8192,1024,False],[2,8192,1024,True]]
            assert [args[3:] for op,args in owner.operations if op=='reply'] == [[2,'101','terminal']]
            assert not any(op=='accept' for op,_ in owner.operations)
        finally:
            assert (await asyncio.wait_for(bridge.close(),5))['clean']
    asyncio.run(run())


def test_stop_after_sealed_batch_abandons_next_unaccepted_generation(native_module):
    class Owner(AsyncOwner):
        def __init__(self):
            super().__init__()
            self.use_tools = True
            self.second = asyncio.Event()
        async def execute_effect(self, op,args):
            if op=='generate' and args[3]==2:
                self.generate_release.clear()
                self.second.set()
            return await super().execute_effect(op,args)
    async def run():
        owner=Owner()
        bridge=NativeResidentBridge(owner)
        try:
            assert bridge.post_user('chat','hello','binding')=='queued'
            await asyncio.wait_for(owner.second.wait(),5)
            lease=NativeLease.decode(bridge.snapshot()['owner'])
            assert bridge.interrupt(lease)=='queued'
            await asyncio.wait_for(owner.closed.wait(),5)
            await until(bridge,lambda s:s['phase']=='idle')
            assert [args[3] for op,args in owner.operations if op=='accept']==[1]
            assert [args[3] for op,args in owner.operations if op=='close_turn']==['interrupted']
        finally:
            owner.generate_release.set()
            assert (await asyncio.wait_for(bridge.close(),5))['clean']
    asyncio.run(run())


def test_native_compaction_folds_waiting_chat_into_fresh_context_before_preflight(native_module):
    class Owner(AsyncOwner):
        def __init__(self):
            super().__init__()
            self.compacting = asyncio.Event()
            self.compact_release = asyncio.Event()
            self.preflights = 0
        async def execute_effect(self, op, args):
            if op == 'preflight':
                self.operations.append((op,args))
                self.preflights += 1
                return advice() if self.preflights == 1 else dict(status='ok',advice='prepared')
            if op == 'compact':
                self.operations.append((op,args))
                self.compacting.set()
                await self.compact_release.wait()
                return dict(status='ok',kind='installed')
            return await super().execute_effect(op,args)
    async def run():
        owner=Owner()
        bridge=NativeResidentBridge(owner)
        try:
            assert bridge.post_user('opening','hello','binding')=='queued'
            await asyncio.wait_for(owner.compacting.wait(),5)
            await until(bridge,lambda s:s['compaction_active'])
            assert bridge.post_user('waiting','more','binding')=='queued'
            await until(bridge,lambda s:s['pending_users']==1)
            owner.compact_release.set()
            await asyncio.wait_for(owner.closed.wait(),5)
            await until(bridge,lambda s:s['phase']=='idle')
            assert [op for op,_ in owner.operations][:6] == ['open','preflight','compact','interject','preflight','generate']
            assert [args[3][0]['message_id'] for op,args in owner.operations if op=='interject'] == ['waiting']
            assert not bridge.snapshot()['pending_users']
            assert not bridge.snapshot()['compaction_active']
        finally:
            owner.compact_release.set()
            assert (await asyncio.wait_for(bridge.close(),5))['clean']
    asyncio.run(run())


def test_native_terminal_failure_feedback_never_accepts_provider_draft(native_module):
    async def run():
        class Owner(AsyncOwner):
            async def execute_effect(self,op,args):
                if op=='generate':
                    self.operations.append((op,args))
                    return dict(status='ok',failure_text='101')
                if op=='reply':
                    self.operations.append((op,args))
                    return dict(status='ok',stream_update_id='stream-101')
                return await super().execute_effect(op,args)
        owner=Owner(); bridge=NativeResidentBridge(owner)
        try:
            assert bridge.post_user('chat','hello','route')=='queued'
            await asyncio.wait_for(owner.closed.wait(),5)
            await until(bridge,lambda s:s['phase']=='idle')
            assert [op for op,_ in owner.operations]==['open','preflight','generate','reply','close_turn']
        finally: assert (await asyncio.wait_for(bridge.close(),5))['clean']
    asyncio.run(run())
