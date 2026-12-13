"""Real registered Pal services under the native resident host, no Python scheduler."""
from __future__ import annotations

import asyncio
import hashlib
import json
from pathlib import Path

from pal.channel.source import ChannelEventSource
from pal.control.runtime_contracts import CORE_CONTROL
from pal.control.contracts import ControlAction, ControlCommandSpec, ControlRoute
from pal.core.control_action_registry import ControlActionSpec
from pal.core.module_registry import ModuleHandle
from pal.control.capabilities import register_with_core as register_control
from pal.control.service import ControlPlane
from tests.legacy_host.registration import register_native_with_core
from tests.legacy_host.memory_maintenance import SLEEP_REPLY
from tests.legacy_host.native_host import NativeCoreHost
from tests.legacy_host.tool_stagnation import NativeToolStagnationGuard, ToolExecutionRecord
from pal.foundation import EventEnvelope
from pal.packages.notifications import PackageCompletionSource
from pal.shared import ChannelEnvelope, EndpointConfig, EventKind, ResponseHandle, SourceKind
from tests.test_native_live_bridge import native_module, until  # noqa: F401


def test_native_core_host_real_channel_and_package_source_control_port(native_module, tmp_path, monkeypatch):
    experiment=Path(__file__).resolve().parents[1]/'experiments'/'native_core'
    for subdir in ('edge','corpus','evidence'):
        monkeypatch.syspath_prepend(str(experiment/subdir))
    import pal_native_edge as edge
    fixture,=(experiment/'corpus'/'packages').glob('ordinary.openai_completion.*.palcorpus')
    root=tmp_path/'root'; root.mkdir()
    class Gates:
        def arrive(self, _): return True
    session=edge.open_session(json.dumps(dict(script='ordinary',wire='openai_completion', corpus_file=str(fixture),
        corpus_sha256=hashlib.sha256(fixture.read_bytes()).hexdigest(), recovery_root=str(root),
        evidence_dir=str(tmp_path/'evidence'),capacity=8,resume=False)),Gates())
    owner=session.ports._round_host()
    context=owner.context
    from tests.legacy_host.native_module_lifecycle import NativeLifecycleDirectory
    assert not context.lifecycle_owner_registry.owners
    context.lifecycle_owner_registry = NativeLifecycleDirectory(native_module)
    channel=session.ports.outbox
    context.port_registry['channel:channel']=channel
    context.port_registry['agent_io:output']=channel
    context.event_source_registry.attach('channel',ChannelEventSource(channel))

    def envelope(identity, text):
        return ChannelEnvelope(EventEnvelope(event_kind=EventKind.USER_MESSAGE,source_kind=SourceKind.CHANNEL,
            event_id=identity,payload={'text':text}), EndpointConfig('endpoint','fixture','route'),
            ResponseHandle('endpoint',{'message_id':identity}))

    async def run():
        core=NativeCoreHost(context,owner.runtime_config)
        assert isinstance(core.agent_turn_runtime.guard_host.guard, NativeToolStagnationGuard)
        if getattr(native_module, "COMPACT_CHECKPOINT_ENABLED", False):
            from pal.llm.native_compact_policy import NativePalCompactionPolicy
            assert type(core.agent_turn_runtime.compaction_engine.policy) is NativePalCompactionPolicy
        # The fixture's standalone round host already placed its prompt
        # provider. Replace that fixture registration with the actual core module.
        context.prompt_fragment_registry.unregister_module('core')
        register_native_with_core(core)
        register_control(context,ControlPlane())
        control=context.require_port(CORE_CONTROL)
        source=PackageCompletionSource(context)
        observed=[]; ended=asyncio.Event()
        original=core.effects.execute_effect
        async def execute(operation,args):
            turn=args[0]
            if operation=='generate':
                if turn.startswith('package:'):
                    owner.transport.attach([{'payload':{'choices':[{'message':{'role':'assistant','content':'Package job completed.'},'finish_reason':'stop'}], 'usage':{'prompt_tokens':5,'completion_tokens':2}}}])
                else:
                    owner.transport.attach(session._next_request_frames())
            if operation=='invoke':
                call=core.active_turn_context(turn).pending_tool_call_batch[len(core.active_turn_context(turn).pending_tool_results)]
                owner._pending_tool_response=(call.call_id,call.name,session._tool_response(call.call_id))
                if call.call_id=='call_1':
                    notify=source.notifier(turn)
                    assert notify is not None
                    notify({'job_id':'native-host-job','status':'ready'})
            if operation=='close_turn' and core.active_turn_context(turn) is not None:
                guard=core.agent_turn_runtime.guard_host.guard
                guard.observe_batch(turn, [ToolExecutionRecord(turn, 1, 'fixture', 'repeat'),
                                           ToolExecutionRecord(turn, 2, 'fixture', 'repeat')])
                assert guard.last_result_repeated(turn)
            result=await original(operation,args)
            if operation=='close_turn' and result.get('memory')=='closed':
                assert not core.agent_turn_runtime.guard_host.guard.last_result_repeated(turn)
            observed.append((operation,turn,result))
            if operation=='close_turn' and turn.startswith('package:'):
                ended.set()
            return result
        core.effects.execute_effect=execute
        core.bind_async_wakeup_sources()
        try:
            assert not hasattr(core,'main_loop') and not hasattr(core,'turn_manager')
            assert not hasattr(core.state,'pending_channel_turns')
            channel.emit(envelope('chat','Please read the alpha and beta notes and summarize them.'))
            await asyncio.wait_for(ended.wait(),20)
            await until(core.bridge,lambda s:s['phase']=='idle' and not s['owner_work_active'] and not s['source_scan_pending'])
            assert [turn for op,turn,_ in observed if op in {'open','open_background'}]==['chat','package:native-host-job:completed']
            assert [op for op,turn,_ in observed if turn=='chat'].count('invoke')==2
            assert core.state.compaction_user_turn_count==1
            assert not source.pending and not source.tasks
            assert len(session.ports.history_snapshot())==2
            status = ChannelEnvelope(EventEnvelope(event_kind=EventKind.SLASH_COMMAND,source_kind=SourceKind.CHANNEL,
                event_id='status',payload={'text':'/status'}), EndpointConfig('endpoint','fixture','route'),
                ResponseHandle('endpoint',{'message_id':'status'}))
            def queued_texts():
                deliveries = [*channel.outbox, *(delivery.item for hub in channel.endpoint_hubs.values() for delivery in hub.buffer)]
                return [getattr(item, 'text', '') for item in deliveries]

            channel.emit(status)
            await until(core.bridge, lambda view: any('Pal status' in text for text in queued_texts())
                        and not view['owner_work_active'] and not view['source_scan_pending']
                        and not channel.mailbox.has_pending())

            # Plugin contributions keep their own command and action names.
            # The same registered ingress must dispatch canonical, alias and
            # withdrawn commands through the native owner without a Python main loop.
            invocations = []
            def plugin_command(invocation):
                return ControlAction(action_kind='plugin_trial_action', target_scope='trial_plugin',
                                     route=invocation.route, args={'argv': list(invocation.argv)})
            async def plugin_action(action):
                invocations.append(action.args['argv'])
                await control.reply(action, 'plugin action completed')
            plugin = ModuleHandle(module_id='trial_plugin', tier='detachable', detachable=True,
                control_commands=(ControlCommandSpec(name='trial_plugin', aliases=('trial_alias',),
                    description='Test plugin-owned command', handler=plugin_command),),
                control_action_handlers={'plugin_trial_action': ControlActionSpec(plugin_action)})
            context.register_module(plugin)
            def slash(identity, text):
                return ChannelEnvelope(EventEnvelope(event_kind=EventKind.SLASH_COMMAND,
                    source_kind=SourceKind.CHANNEL, event_id=identity, payload={'text':text}),
                    EndpointConfig('endpoint','fixture','route'),
                    ResponseHandle('endpoint',{'message_id':identity}))
            try:
                for index, command in enumerate(('/trial_plugin a', '/trial_alias b')):
                    channel.emit(slash(f'plugin-{index}', command))
                    await until(core.bridge, lambda view: len(invocations)==index+1
                                and not view['owner_work_active'] and not view['source_scan_pending'])
                assert invocations == [['a'], ['b']]
            finally:
                context.unregister_module(plugin)
            # Unknown slash commands intentionally become ordinary input in
            # both old and new residents. Check withdrawal without starting a
            # generation or changing the existing unknown-command policy.
            plane = context.require_port('control:control')
            assert plane.registry.resolve('trial_plugin') is None
            assert plane.registry.resolve('trial_alias') is None
            assert context.control_action_registry.resolve('plugin_trial_action') is None
            assert invocations == [['a'], ['b']]
            await until(core.bridge, lambda view: not view['owner_work_active'] and not view['source_scan_pending'])
            token=await control.try_enter_memory_maintenance_async()
            assert token is not None
            control.begin_memory_sleep(token,component='dreaming')
            channel.emit(envelope('sleeping','This must not become a turn'))
            await until(core.bridge, lambda s: SLEEP_REPLY in queued_texts() and not s['owner_work_active'])
            assert await control.leave_memory_maintenance_async(token)
            assert not any(turn=='sleeping' for _,turn,_ in observed)
            route=ControlRoute('endpoint','fixture',{'message_id':'reset'},'reset-scope')
            def control_event(action):
                core.receive_event(EventEnvelope(event_kind=EventKind.CONTROL_ACTION,source_kind=SourceKind.CONTROL,payload=action))
            control_event(ControlAction(action_kind='open_reset_confirm',target_scope='memory',route=route))
            await until(core.bridge,lambda _:control.requests.get('reset-scope','reset_confirm') is not None)
            request=control.requests.get('reset-scope','reset_confirm')
            control_event(ControlAction(action_kind='reset_memory',target_scope='memory',route=route,args={'request_id':request.request_id}))
            await until(core.bridge,lambda s:control.requests.get('reset-scope','reset_confirm') is None and not s['owner_work_active'] and s['control_hold'] is None)
            assert not session.ports.history_snapshot()
        finally:
            source.close()
            token=core.control_runtime.transactions.maintenance_token
            if token is not None: await control.leave_memory_maintenance_async(token)
            assert (await asyncio.wait_for(core.close_async(),10))['clean']
    try:
        asyncio.run(run())
    finally:
        session.shutdown()


def test_native_host_startup_retains_due_callbacks_until_service_activation(native_module):
    from pal.core.runtime_config import RuntimeConfig
    from tests.core_factory import build_context
    async def run():
        from tests.legacy_host.native_module_lifecycle import NativeLifecycleDirectory
        context=build_context(lifecycle_owner_registry=NativeLifecycleDirectory(native_module)); core=NativeCoreHost(context,RuntimeConfig.defaults())
        context.port_registry.register(CORE_CONTROL,core.control_runtime)
        fired=asyncio.Event()
        async def callback(): fired.set()
        scope=core.control_runtime.open_timer_scope()
        try:
            scope.schedule(0,callback)
            await until(core.bridge,lambda s:not s['serving'])
            async with asyncio.timeout(5):
                while not core.bridge.timers._native_due: await asyncio.sleep(0.001)
            assert not fired.is_set()
            assert await core.control_runtime.try_enter_memory_maintenance_async() is None
            core.bind_async_wakeup_sources()
            await asyncio.wait_for(fired.wait(),5)
            assert core.bridge.snapshot()['serving']
        finally:
            scope.close()
            assert (await asyncio.wait_for(core.close_async(),5))['clean']
            context.execution_runtime.shutdown()
    asyncio.run(run())


def test_native_invoke_defers_revoked_alias_to_execution():
    """Accepted tool batches retain a paired result for a withdrawn tool."""
    import asyncio
    from types import SimpleNamespace
    from tests.legacy_host.native_effects import NativeRoundEffects
    from pal.shared.tool_protocol import ToolCallIR

    async def run():
        effects = object.__new__(NativeRoundEffects)
        effects._batch = "batch-1"
        effects._native_finalization = False
        call = ToolCallIR(name="withdrawn", arguments={}, call_id="call-1")
        ctx = SimpleNamespace(llm_round_index=1, accepted_tool_batch_open=True, stop_after_tool_batch=False,
                              pending_tool_results=[], pending_tool_call_batch=[call])
        seen = []

        async def invoke(effect, continuation, *, deferred_seal):
            assert effect.tool_call is call and continuation is ctx and deferred_seal
            seen.append(effect.tool_call)
            return SimpleNamespace(payload=SimpleNamespace(ok=False))

        effects.executor = SimpleNamespace(invoke_tool_effect=invoke)
        active = SimpleNamespace(context=ctx)
        result = await effects._invoke(active, 1, "batch-1", "call-1")
        assert result["status"] == "ok" and result["tool_ok"] is False
        assert seen == [call]

    asyncio.run(run())


def test_native_invocation_position_is_the_exact_owner_view():
    import asyncio
    from types import SimpleNamespace
    import pytest
    from tests.legacy_host.native_effects import NativeRoundEffects
    from pal.core.turns import NativeToolPosition
    from pal.shared.tool_protocol import ToolCallIR

    async def run():
        effects = object.__new__(NativeRoundEffects)
        effects._batch = "batch-2"
        effects._native_finalization = True
        call = ToolCallIR(name="second", arguments={}, call_id="b")
        ctx = SimpleNamespace(llm_round_index=999, accepted_tool_batch_open=True, stop_after_tool_batch=False,
                              pending_tool_results=[object()], pending_tool_call_batch=[object(), call])
        position = NativeToolPosition(1, 2, 7)
        seen = []

        async def invoke(effect, continuation, *, deferred_seal, native_finalization, native_position):
            assert effect.tool_call is call and continuation is ctx
            assert deferred_seal and native_finalization and native_position is position
            assert ctx.llm_round_index == 3
            seen.append(effect.tool_call)
            return SimpleNamespace(payload=SimpleNamespace(ok=True), finalization_required=False)

        effects.executor = SimpleNamespace(invoke_tool_effect=invoke)
        active = SimpleNamespace(context=ctx)
        assert (await effects._invoke(active, 3, "batch-2", "b", position=NativeToolPosition(0, 2, 7)))["kind"] == "stale"
        assert (await effects._invoke(active, 3, "batch-2", "b", position=NativeToolPosition(1, 3, 7)))["kind"] == "stale"
        assert (await effects._invoke(active, 3, "batch-2", "forged", position=position))["kind"] == "stale"
        assert not seen and ctx.llm_round_index == 999
        result = await effects._invoke(active, 3, "batch-2", "b", position=position)
        assert result == {"status": "ok", "call_id": "b", "tool_ok": True, "stop_after_batch": False,
                          "finalization_required": False}
        assert seen == [call]
        for values in ((True, 2, 1), (2, 2, 2), (1, 2, 0), (0, 1, 2**64-1)):
            with pytest.raises(ValueError, match="invocation position"):
                NativeToolPosition(*values)

    asyncio.run(run())
