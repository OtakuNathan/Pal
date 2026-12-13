"""Production bootstrap/run/shutdown in an isolated private runtime."""
from __future__ import annotations

import asyncio

import pytest

from tests.legacy_host.service import compose_runtime
from pal.control.runtime_contracts import CORE_CONTROL
from tests.legacy_host.native_host import NativeCoreHost
from pal.llm import LLMEndpointRepository, RuntimeSettingRepository
from tests.legacy_runtime_app import PalRuntimeApp
from pal.foundation import EventEnvelope
from pal.shared import ChannelEnvelope, EndpointConfig, EventKind, SourceKind
from pal.wizard import WizardService
from tests.test_native_live_bridge import native_module  # noqa: F401
from tests.test_runtime_stability import _MemoryEndpoint


def test_mixed_native_runtime_app_bootstrap_and_join(native_module,tmp_path,monkeypatch):
    from tests.legacy_host.native_profile import _PILOTS
    from tests.legacy_host import native_host
    from tests.legacy_host.tool_stagnation import NativeToolStagnationGuard
    native_side = native_host.NativeBtwSession
    side_guards = []
    def observed_side(core, *args):
        session = native_side(core, *args)
        guard = session.services.runtime.guard_host.guard
        assert isinstance(guard, NativeToolStagnationGuard)
        assert guard is not core.agent_turn_runtime.guard_host.guard
        side_guards.append(guard)
        return session
    monkeypatch.setattr(native_host, "NativeBtwSession", observed_side)

    from pal.memory.persistence.journal import open_resident_journal
    for variable in _PILOTS.values():
        monkeypatch.delenv(variable, raising=False)
    async def run():
        wizard=WizardService()
        provisioned=wizard.provision_stub_runtime(tmp_path/'runtime')
        stub=LLMEndpointRepository().get('stub-stub-model')
        assert stub is not None
        stub.context_window=200_000
        stub.max_output_tokens=8192
        stub.save()
        RuntimeSettingRepository().set_active_llm_endpoint_id('stub-stub-model')
        handle=compose_runtime(wizard=wizard,registration=provisioned.registration,
            database=provisioned.database,native_core=True)
        assert isinstance(handle.core,NativeCoreHost)
        from pal.control.native_lexer import NativeCommandLexer
        assert isinstance(handle.core.context.require_port("control:control").lexer, NativeCommandLexer)
        profile = handle.native_profile
        assert profile is not None and profile.mode == "default"
        assert profile.execution == bool(getattr(native_module, "EXECUTION_ROUTES_ENABLED", False))
        assert profile.http == bool(getattr(native_module, "HTTP_ENABLED", False))
        assert profile.websocket == bool(getattr(native_module, "WS_ENABLED", False))
        assert profile.history_payload == bool(getattr(native_module, "HISTORY_PAYLOAD_ENABLED", False))
        assert handle.core.context.require_port(CORE_CONTROL) is handle.core.control_runtime
        endpoint=_MemoryEndpoint(endpoint=EndpointConfig(endpoint_id='memory_native',channel_kind='memory',binding_key='memory://native'))
        handle.channel_runtime.register_endpoint(endpoint)
        app=PalRuntimeApp(handle)
        task=asyncio.create_task(app.run(),name='private.native.app')
        try:
            async with asyncio.timeout(25):
                while not handle.core.bridge.snapshot()['serving'] or not handle.core._started:
                    if task.done(): task.result()
                    await asyncio.sleep(0.01)
                endpoint.accept_raw({'text':'native production bootstrap smoke'},event_kind=EventKind.USER_MESSAGE,reply_target={'session_id':'native'})
                while not endpoint.sent_replies:
                    if task.done(): task.result()
                    await asyncio.sleep(0.01)
                while handle.core.bridge.snapshot()['phase']!='idle':
                    await asyncio.sleep(0.01)
            assert handle.core.state.compaction_user_turn_count==1
            assert any('stub response' in text for text in endpoint.sent_replies), endpoint.sent_replies
            before=len(handle.memory_service.history.turns)
            handle.channel_runtime.emit(ChannelEnvelope(
                EventEnvelope(event_kind=EventKind.USER_MESSAGE, source_kind=SourceKind.CHANNEL,
                              payload={"text": "/btw native temporary smoke"}),
                endpoint.endpoint, endpoint.build_response_handle(reply_target={"session_id": "native"}),
            ))
            async with asyncio.timeout(15):
                while len(endpoint.sent_replies)<2 or handle.core.bridge.snapshot()['temporary_hold'] is not None:
                    if task.done(): task.result()
                    await asyncio.sleep(0.01)
            assert 'stub response' in endpoint.sent_replies[-1], endpoint.sent_replies
            assert len(side_guards) == 1
            assert len(handle.memory_service.history.turns)==before
            assert handle.core.state.compaction_user_turn_count==1
            assert not hasattr(handle.core,'main_loop') and not hasattr(handle.core,'turn_manager')
        finally:
            if not task.done():
                task.cancel()
            try: await task
            except asyncio.CancelledError: pass
        assert app.last_checkpoint_status=='l1_saved',app.last_checkpoint_error
        assert handle.core._closed
        if profile.persistence:
            # The native async owner is joined and cannot be borrowed after
            # shutdown. Portable rollback reopens the same durable format.
            assert app.history.native_async_store is app.history.store
            store = open_resident_journal(provisioned.registration.runtime.runtime_root, read_only=True)
            try:
                assert store.read() is not None
            finally:
                store.close()
        else:
            assert app.history.store.read() is not None
    asyncio.run(run())
