"""The opt-in Portal extension runs the real FF resident on an owner asyncio loop."""
from __future__ import annotations

import asyncio
import json
import os
import sys
from pathlib import Path

import pytest

from pal.control.runtime_contracts import BackgroundObservation
from tests.legacy_host.native_bridge import NativeResidentBridge
from pal.foundation import EventEnvelope
from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
from pal.shared import EndpointConfig, ResponseHandle, TurnDeliveryBinding


@pytest.fixture
def native_module():
    build = os.environ.get("PAL_NATIVE_LIVE_DIR")
    if build:
        sys.path.insert(0, str(Path(build)))
    try:
        yield pytest.importorskip("_pal_native_resident", reason="opt-in Portal native extension not built")
    finally:
        if build:
            sys.path.remove(str(Path(build)))


@pytest.mark.parametrize("rich", [False, True])
@pytest.mark.parametrize("already_active", [True, False], ids=["queued", "idle"])
def test_registered_channel_input_can_open_a_later_turn(native_module, rich, already_active):
    from types import SimpleNamespace
    from weakref import ref
    from tests.legacy_host.native_effects import NativeRoundEffects
    from pal.llm.ir import ArtifactRefPartIR
    from pal.shared import ChannelEnvelope, EventKind

    if not getattr(native_module, "REGISTERED_INTERJECTION_BODY_ENABLED", False):
        pytest.skip("registered channel bodies required")
    if not already_active and not getattr(native_module, "HISTORY_REGISTERED_OPENING_ENABLED", False):
        pytest.skip("registered opening required")

    async def run():
        owner = NativeRoundEffects(SimpleNamespace(executor=None))
        bridge = NativeResidentBridge(owner, queued_users=2, queued_events=4)
        try:
            assert bridge.barrier("pause", True) == "queued"
            if already_active:
                owner._active = SimpleNamespace(lease=SimpleNamespace(kind="chat"))
            binding = TurnDeliveryBinding(EndpointConfig("origin", "fixture", "route"), ResponseHandle("origin", {"request_id": "r"}), "scope")
            parts = (TextPartIR("你好\0"), ArtifactRefPartIR("a")) if rich else (TextPartIR("你好\0"),)
            message = LLMMessageIR(MessageRole.USER, parts, message_id="ir-identity", semantic_kind="authored",
                                   metadata={"nested": [2, "中"]})
            weak = ref(message)
            event = EventEnvelope(EventKind.USER_MESSAGE, "channel", message, "same-correlation", "stamp", "event-identity")
            envelope = ChannelEnvelope(event, binding.endpoint, binding.response_handle, binding)
            assert owner.post_user(bridge, envelope) == "queued"
            assert owner.post_user(bridge, envelope) == "duplicate"
            del event, envelope, message
            assert weak() is None and len(owner._users) == 1

            owner._active = None
            async def opened(lease, event, actual_binding, correlation, consume, registered_body=None):
                assert (registered_body is not None) == bool(getattr(native_module, "HISTORY_REGISTERED_OPENING_ENABLED", False))
                assert actual_binding is binding and correlation == "same-correlation"
                assert event.event_id == lease.turn == "event-identity" and event.created_at == "stamp"
                assert event.payload == LLMMessageIR(MessageRole.USER, parts, message_id="ir-identity",
                    semantic_kind="authored", metadata={"nested": [2, "中"]})
                consume()
                return {"status": "ok", "point": "saved"}
            owner._open = opened
            # The barrier keeps the next input in the actual FF FIFO until the check below.
            reference, = owner._users
            assert (await owner.execute_effect("open", ["wrong", 1, 1, "wrong", None, reference]))["kind"] == "stale"
            fixture = AsyncOwner()
            dispatch = owner.execute_effect
            async def execute(operation, args):
                if operation == "open":
                    return await dispatch(operation, args)
                return await fixture.execute_effect(operation, args)
            owner.execute_effect = execute
            assert bridge.barrier("pause", False) == "queued"
            await asyncio.wait_for(fixture.closed.wait(), 5)
            await until(bridge, lambda view: view["phase"] == "idle")
            assert not owner._users and fixture.generating.is_set()
        finally:
            owner._active = None
            await bridge.close()
            owner.release_unadmitted_inputs()
    asyncio.run(run())


def observation(name="background"):
    return BackgroundObservation(EventEnvelope(event_kind="packages.job.completed", source_kind="packages",
        event_id=name, payload=LLMMessageIR(role=MessageRole.USER, parts=(TextPartIR("job complete"),),
            semantic_kind="runtime_context_artifact")),
        TurnDeliveryBinding(EndpointConfig("tg", "telegram", "original"), ResponseHandle("tg", {}), "scope"),
        "initiating-turn")


class AsyncOwner:
    def __init__(self):
        self.operations = []
        self.opened = asyncio.Event()
        self.generating = asyncio.Event()
        self.generate_release = asyncio.Event()
        self.generate_release.set()
        self.closed = asyncio.Event()
        self.close_release = asyncio.Event()
        self.close_release.set()
        self.refs = {}
        self.next_ref = 0
        self.abandoned = []
        self.latched = []
        self.after_accept = asyncio.Event()
        self.invoke_release = asyncio.Event()
        self.invoke_release.set()
        self.use_tools = False
        self.pending_close_once = False
        self.close_attempts = 0

    def register_background(self, event):
        self.next_ref += 1
        self.refs[self.next_ref] = event
        return self.next_ref

    def discard_background(self, ref):
        return self.refs.pop(ref, None) is not None

    def abandon_generation(self, lease):
        self.abandoned.append(lease)

    def latch_stop(self, lease):
        self.latched.append(lease)

    async def execute_effect(self, operation, args):
        self.operations.append((operation, args))
        if operation in {"open", "open_background"}:
            if operation == "open_background":
                assert self.refs[args[3]].event.event_id == args[0]
            self.opened.set()
            return dict(status="ok", point="saved")
        if operation == "preflight":
            return dict(status="ok", advice="prepared")
        if operation == "interject":
            return dict(status="ok", acknowledged_prefix=len(args[3]))
        if operation == "generate":
            self.generating.set()
            try:
                await self.generate_release.wait()
            except asyncio.CancelledError:
                # This fixture holds before sending to a provider.
                return dict(status="fault", kind="cancelled", extent="not_applied", diagnostic="cancelled before send")
            return dict(status="ok", draft=str(args[3]))
        if operation == "accept":
            if self.use_tools and args[3] == 1:
                return dict(status="ok", kind="batch", batch="90", calls=["a", "b"], mid_text="91")
            return dict(status="ok", kind="answer", text="92")
        if operation == "present_update":
            return dict(status="ok", presented=True)
        if operation == "invoke":
            self.after_accept.set()
            await self.invoke_release.wait()
            return dict(status="ok", call_id=args[-1], tool_ok=True)
        if operation == "seal_round":
            return dict(status="ok", point="saved")
        if operation == "reply":
            return dict(status="ok", reply_id="reply")
        if operation == "close_turn":
            self.close_attempts += 1
            self.closed.set()
            await self.close_release.wait()
            if self.pending_close_once and self.close_attempts == 1:
                return dict(status="close", memory="pending", checkpoint="not_attempted",
                    diagnostic=dict(kind="closure_pending", diagnostic="known pending"))
            return dict(status="close", memory="closed", checkpoint="saved", diagnostic=None)
        raise AssertionError(operation)


async def until(bridge, predicate):
    # Owner view notification, not a timed polling loop.
    event = asyncio.Event()
    bridge.on_changed = event.set
    async with asyncio.timeout(5):
        while not predicate(bridge.snapshot()):
            event.clear()
            await event.wait()


def test_live_owner_two_rounds_and_background_priority(native_module):
    async def run():
        owner = AsyncOwner()
        owner.use_tools = True
        owner.generate_release.clear()
        bridge = NativeResidentBridge(owner)
        try:
            assert bridge.post_user("chat", "hello", "binding") == "queued"
            await asyncio.wait_for(owner.generating.wait(), 5)
            # The owner loop remains responsive during the actual native request.
            assert await bridge.offer_background_observation(observation()) is None
            assert not owner.refs
            owner.generate_release.set()
            await asyncio.wait_for(owner.closed.wait(), 5)
            await until(bridge, lambda s: s["phase"] == "idle")
            assert [op for op, _ in owner.operations] == ["open", "preflight", "generate", "accept",
                "present_update", "invoke", "invoke", "seal_round", "preflight", "generate", "accept",
                "seal_round", "reply", "close_turn"]
            assert [args[3] for op, args in owner.operations if op == "generate"] == [1, 2]
            assert not bridge.transport.complete("1", '{"status":"ok","point":"saved"}')
        finally:
            owner.generate_release.set()
            assert (await asyncio.wait_for(bridge.close(), 5))["clean"]
    asyncio.run(run())


@pytest.mark.parametrize("refuse_batch", [False, True])
@pytest.mark.parametrize("compact", [False, True])
@pytest.mark.parametrize("typed", [False, True])
def test_native_finalization_latches_after_first_result(native_module, refuse_batch, compact, typed):
    if not getattr(native_module, "TURN_FINALIZATION_OWNER_ENABLED", False):
        pytest.skip("native finalization mode required")

    class Owner(AsyncOwner):
        async def execute_effect(self, operation, args):
            if compact and operation == "generate" and args[3] == 2:
                self.operations.append((operation, args))
                return dict(status="ok", advice="needs_compaction", target_input_budget=8192,
                            reserved_output_tokens=1024)
            if operation == "compact":
                self.operations.append((operation, args))
                return dict(status="ok", kind="installed")
            result = await super().execute_effect(operation, args)
            if operation == "invoke":
                result["finalization_required"] = args[-1] == "a"
            if operation == "accept" and args[3] == (3 if compact else 2) and refuse_batch:
                return dict(status="ok", kind="batch", batch="93", calls=["forbidden"], mid_text=None)
            return result

    async def run():
        owner = Owner()
        owner.use_tools = True
        bridge = NativeResidentBridge(owner)
        bridge._typed_notices = typed
        try:
            assert bridge.post_user("chat", "hello", "binding") == "queued"
            await asyncio.wait_for(owner.closed.wait(), 5)
            await until(bridge, lambda view: view["phase"] == "idle")
            assert [args[-1] for op, args in owner.operations if op == "invoke"] == ["a", "b"]
            if getattr(native_module, "TURN_POSITION_OWNER_ENABLED", False):
                assert [args[3:] for op, args in owner.operations if op == "invoke"] == [
                    [1, "90", 0, 2, 0, "a"], [1, "90", 1, 2, 1, "b"]]
                assert [args[3] for op, args in owner.operations if op == "preflight"] == (
                    [1, 2, 3] if compact else [1, 2])
                assert [args[3:] for op, args in owner.operations if op == "seal_round"] == (
                    [[1, "90"]] if refuse_batch else [[1, "90"], [3 if compact else 2, None]])
            for operation in ("preflight", "generate", "accept"):
                expected = [False, True, True] if compact and operation != "accept" else [False, True]
                assert [args[-1] for op, args in owner.operations if op == operation] == expected
            assert [args[3] for op, args in owner.operations if op == "close_turn"] == [
                "aborted" if refuse_batch else "completed"]
            assert sum(op == "reply" for op, _ in owner.operations) == (0 if refuse_batch else 1)
        finally:
            report = await asyncio.wait_for(bridge.close(), 5)
            assert report["clean"] is not refuse_batch
            assert [(fault["kind"], fault["extent"]) for fault in report["unresolved"]] == (
                [("schema", "uncertain")] if refuse_batch else [])

    asyncio.run(run())


def test_native_position_advances_only_after_matching_result(native_module):
    if not getattr(native_module, "TURN_POSITION_OWNER_ENABLED", False):
        pytest.skip("native tool position required")

    class Owner(AsyncOwner):
        async def execute_effect(self, operation, args):
            result = await super().execute_effect(operation, args)
            if operation == "accept" and args[3] == 2:
                return dict(status="ok", kind="batch", batch="93", calls=["c"], mid_text=None)
            return result

    async def run():
        owner = Owner()
        owner.use_tools = True
        bridge = NativeResidentBridge(owner)
        try:
            assert bridge.post_user("chat", "hello", "binding") == "queued"
            await asyncio.wait_for(owner.closed.wait(), 5)
            await until(bridge, lambda view: view["phase"] == "idle")
            assert [args[3:] for op, args in owner.operations if op == "invoke"] == [
                [1, "90", 0, 2, 0, "a"], [1, "90", 1, 2, 1, "b"],
                [2, "93", 0, 1, 2, "c"]]
            assert [args[3:] for op, args in owner.operations if op == "seal_round"] == [
                [1, "90"], [2, "93"], [3, None]]
        finally:
            assert (await asyncio.wait_for(bridge.close(), 5))["clean"]

    asyncio.run(run())


def test_duplicate_user_does_not_transfer_or_consume_capacity(native_module):
    async def run():
        owner = AsyncOwner()
        owner.generate_release.clear()
        bridge = NativeResidentBridge(owner, queued_users=1)
        try:
            assert bridge.post_user("first", "hello", "first-binding") == "queued"
            await asyncio.wait_for(owner.generating.wait(), 5)
            assert bridge.post_user("first", "duplicate", "duplicate-binding") == "duplicate"
            assert bridge.post_user("second", "second", "second-binding") == "queued"
            assert bridge.post_user("second", "duplicate", "duplicate-binding") == "duplicate"
            assert bridge.post_user("third", "full", "third-binding") == "full"
            owner.generate_release.set()
            await until(bridge, lambda s: s["phase"] == "idle" and s["pending_users"] == 0)
            assert [args[0] for op, args in owner.operations if op == "open"] == ["first", "second"]
        finally:
            owner.generate_release.set()
            assert (await asyncio.wait_for(bridge.close(), 5))["clean"]
    asyncio.run(run())



def test_async_user_admission_receipts_preserve_duplicate_and_capacity(native_module):
    from types import SimpleNamespace

    if not getattr(native_module, "USER_ASYNC_ADMISSION_ENABLED", False):
        pytest.skip("native async user admission ABI unavailable")

    async def run():
        owner = AsyncOwner()
        owner.generate_release.clear()
        bridge = NativeResidentBridge(owner, queued_users=1)

        async def admit(identity, reference):
            envelope = SimpleNamespace(event=SimpleNamespace(event_id=identity))
            return await asyncio.wait_for(bridge.post_registered_user_async(envelope, reference), 5)

        try:
            assert await admit("first", "1") == "queued"
            await asyncio.wait_for(owner.generating.wait(), 5)
            assert await admit("first", "2") == "duplicate"
            assert await admit("second", "3") == "queued"
            assert await admit("second", "4") == "duplicate"
            assert await admit("third", "5") == "full"
            assert not bridge._user_admissions
            owner.generate_release.set()
            await until(bridge, lambda s: s["phase"] == "idle" and s["pending_users"] == 0)
            assert [args[0] for op, args in owner.operations if op == "open"] == ["first", "second"]
        finally:
            owner.generate_release.set()
            assert (await asyncio.wait_for(bridge.close(), 5))["clean"]

    asyncio.run(run())

def test_background_stop_waits_for_close_and_chat_successor(native_module):
    async def run():
        owner = AsyncOwner()
        owner.generate_release.clear()
        owner.close_release.clear()
        bridge = NativeResidentBridge(owner)
        try:
            receipt = await asyncio.wait_for(bridge.offer_background_observation(observation()), 5)
            assert receipt is not None
            await asyncio.wait_for(owner.generating.wait(), 5)
            assert bridge.post_user("waiting", "user", "route") == "queued"
            receipt.request_cancel()
            await asyncio.wait_for(owner.closed.wait(), 5)
            assert not receipt.completion.done() and owner.refs
            assert not any(op == "open" for op, _ in owner.operations)
            owner.close_release.set()
            outcome = await asyncio.wait_for(receipt.completion, 5)
            assert outcome.status == "interrupted"
            assert not owner.refs and len(owner.abandoned) == 1
            owner.generate_release.set()
            await until(bridge, lambda s: s["phase"] == "idle" and s["pending_users"] == 0)
            assert [args[0] for op, args in owner.operations if op == "open"] == ["waiting"]
        finally:
            owner.generate_release.set(); owner.close_release.set()
            assert (await asyncio.wait_for(bridge.close(), 5))["clean"]
    asyncio.run(run())


def test_stop_after_accept_settles_batch_and_never_cancels_owner_tool(native_module):
    async def run():
        owner = AsyncOwner(); owner.use_tools = True; owner.invoke_release.clear()
        bridge = NativeResidentBridge(owner)
        try:
            receipt = await asyncio.wait_for(bridge.offer_background_observation(observation()), 5)
            await asyncio.wait_for(owner.after_accept.wait(), 5)
            receipt.request_cancel()
            owner.invoke_release.set()
            assert (await asyncio.wait_for(receipt.completion, 5)).status == "interrupted"
            assert [args[-1] for op, args in owner.operations if op == "invoke"] == ["a", "b"]
            assert [op for op, _ in owner.operations].count("generate") == 1
            assert not owner.abandoned
        finally:
            owner.invoke_release.set()
            assert (await asyncio.wait_for(bridge.close(), 5))["clean"]
    asyncio.run(run())


def test_close_retry_gets_distinct_attempt_and_stale_terminal_is_inert(native_module):
    import select
    session = native_module.LiveSession(8, 8, False, True)
    assert session.post_user("chat", "text", "binding") == "queued"
    first_close = None
    for _ in range(30):
        assert select.select([session.wake_fd()], [], [], 5)[0]
        for notice in json.loads(session.drain_json()):
            if notice["type"] == "stopped":
                assert json.loads(session.join_json())["clean"]
                return
            if notice["type"] != "effect":
                continue
            attempt, operation, args = notice["attempt"], notice["operation"], notice["args"]
            if operation == "close_turn":
                if first_close is None:
                    first_close = (attempt, args)
                    terminal = dict(status="close", memory="pending", checkpoint="not_attempted",
                        diagnostic=dict(kind="closure_pending", diagnostic="pending"))
                    session.request_stop()
                else:
                    assert first_close[0] != attempt and first_close[1] == args
                    assert not session.complete(first_close[0], json.dumps(dict(status="close", memory="closed", checkpoint="saved", diagnostic=None)))
                    terminal = dict(status="close", memory="closed", checkpoint="saved", diagnostic=None)
            else:
                terminal = dict(open=dict(status="ok", point="saved"), preflight=dict(status="ok", advice="prepared"),
                    generate=dict(status="ok", draft="1"), accept=dict(status="ok", kind="answer", text="2"),
                    seal_round=dict(status="ok", point="saved"), reply=dict(status="ok", reply_id="reply"))[operation]
            assert session.complete(attempt, json.dumps(terminal))
    pytest.fail("native loop did not stop")


@pytest.mark.parametrize("mode", ["chat", "background", "interjection", "compact", "source", "stream", "provider_failure"])
def test_live_bridge_runs_real_production_generation_execution_and_history(native_module, tmp_path, monkeypatch, mode):
    """Only provider frames and external tool bodies are fixture I/O.

    The async bridge runs production compiler, projection, Execution, Memory,
    channel outbox and persistence without PalCore or a Python turn program.
    """
    import hashlib
    from tests.legacy_host.native_effects import NativeRoundEffects
    from pal.packages.notifications import completion_observation
    from pal.shared import EventKind
    from pal.shared.agent_io import ChannelEnvelope
    background = mode == "background"

    experiment = Path(__file__).resolve().parents[1] / "experiments" / "native_core"
    for subdir in ("edge", "corpus", "evidence"):
        monkeypatch.syspath_prepend(str(experiment / subdir))
    import pal_native_edge as edge
    fixture, = (experiment / "corpus" / "packages").glob("ordinary.openai_completion.*.palcorpus")
    root = tmp_path / "root"; root.mkdir()
    config = dict(script="ordinary", wire="openai_completion", corpus_file=str(fixture),
        corpus_sha256=hashlib.sha256(fixture.read_bytes()).hexdigest(), recovery_root=str(root),
        evidence_dir=str(tmp_path / "evidence"), capacity=8, resume=False)
    class Gates:
        def arrive(self, _name): return True
    session = edge.open_session(json.dumps(config), Gates())
    host = session.ports._round_host()
    host.context.port_registry["agent_io:output"] = session.ports.outbox
    if mode == "stream":
        monkeypatch.setattr(session.ports.outbox, "supports_stream_delivery", lambda _: True)
    if mode == "provider_failure":
        def failed_frames(endpoint, request):
            host.transport.request = request
            raise OSError("offline provider unavailable")
        monkeypatch.setattr(host.transport, "frames", failed_frames)
    if mode == "compact":
        from pal.llm.contracts import LLMPreflightAdvice
        from pal.shared import LLMPreflightStatus
        from tests.test_compaction_fixtures import _settled_transcript
        memory = host.agent.executor.memory.current
        memory.l1_store.append(_settled_transcript("previous native compact source"))
        memory.history_root.promote()
        original_preflight = host.llm.preflight
        first_advice = True
        async def preflight(request):
            nonlocal first_advice
            if first_advice:
                first_advice = False
                return LLMPreflightAdvice(status=LLMPreflightStatus.COMPACT_REQUIRED,
                    target_input_budget=100_000, reserved_output_tokens=1024)
            return await original_preflight(request)
        monkeypatch.setattr(host.llm, "preflight", preflight)
    registered = getattr(native_module, "REGISTERED_USER_INPUT_ENABLED", False)
    if registered:
        monkeypatch.setattr("tests.legacy_host.native_bridge.extract_text_from_payload",
                            lambda *_: pytest.fail("materialized the registered envelope for FF"))
    actual = []
    replies = []
    class FixtureBusinessOwner(NativeRoundEffects):
        async def execute_effect(self, operation, args):
            if registered and operation == "open":
                entry = self._users[args[5]]
                event_id = entry.event.event_id if isinstance(entry, ChannelEnvelope) else entry.event_id
                assert args[4] is None and event_id == args[3]
            if registered and operation == "interject":
                assert all(item["text"] is None and self._users[item["binding"]].event.event_id == item["message_id"]
                           for item in args[3])
            if operation == "compact":
                from tests.test_runtime_compaction import _valid_pal_payload
                host.transport.attach([{"payload": {"choices": [{"message": {"role": "assistant",
                    "content": _valid_pal_payload("native installed continuity")}, "finish_reason": "stop"}],
                    "usage": {"prompt_tokens": 5, "completion_tokens": 2}}}])
            if operation == "generate":
                host.transport.attach(session._next_request_frames())
            if operation == "invoke":
                call_id = args[-1]
                if mode == "interjection" and call_id == "call_1":
                    self.first_tool.set()
                    await self.tool_release.wait()
                call = self._active.context.pending_tool_call_batch[len(self._active.context.pending_tool_results)]
                host._pending_tool_response = (call_id, call.name, session._tool_response(call_id))
            result = await super().execute_effect(operation, args)
            actual.append((operation, args, result))
            if operation == "generate" and result["status"] == "ok":
                assert host.transport.request is not None
            if operation == "reply" and result["status"] == "ok":
                replies.append(result.get("reply_id") or result["stream_update_id"])
            if operation == "invoke":
                assert host._pending_tool_response is None
            if operation == "close_turn":
                self.closed.set()
            return result

    async def run():
        owner = FixtureBusinessOwner(host.agent)
        owner.closed = asyncio.Event()
        owner.first_tool = asyncio.Event()
        owner.tool_release = asyncio.Event()
        event_owner = None
        if mode == "source":
            from pal.channel.ingress import ChannelIngressCompiler
            from pal.channel.source import ChannelEventSource
            from tests.legacy_host.native_event_owner import NativeEventOwner
            context = host.context
            context.event_source_registry.attach("channel", ChannelEventSource(session.ports.outbox))
            async def prepare(envelope):
                return ChannelIngressCompiler().compile(envelope)
            event_owner = NativeEventOwner(context, prepare_user=prepare,
                submit_user=lambda envelope: owner.post_user(bridge, envelope))
        bridge = NativeResidentBridge(owner, event_owner=event_owner)
        if event_owner is not None:
            session.ports.outbox.on_ready = bridge.notify_sources
        binding = TurnDeliveryBinding(EndpointConfig("endpoint", "fixture", "original"),
            ResponseHandle("endpoint", {"message_id": "opening-msg"}), "original-scope")
        try:
            if background:
                event = completion_observation("native-job", {"status": "ready", "job_id": "native-job"}, "opening-turn")
                admitted = await asyncio.wait_for(bridge.offer_background_observation(BackgroundObservation(event, binding, "opening-turn")), 5)
                assert admitted is not None
                assert (await asyncio.wait_for(admitted.completion, 20)).status == "completed", actual
            else:
                event = EventEnvelope(event_kind=EventKind.USER_MESSAGE, source_kind="channel",
                    event_id="msg", payload={"text": "Please read the alpha and beta notes and summarize them."})
                envelope = ChannelEnvelope(event, binding.endpoint, binding.response_handle, binding)
                if mode == "source":
                    session.ports.outbox.mailbox.put(EventEnvelope(event_kind=EventKind.USER_MESSAGE,
                        source_kind="channel", payload=envelope))
                else:
                    assert owner.post_user(bridge, envelope) == "queued"
                if mode == "interjection":
                    await asyncio.wait_for(owner.first_tool.wait(), 20)
                    second_binding = TurnDeliveryBinding(EndpointConfig("second", "fixture", "second-route"),
                        ResponseHandle("second", {"message_id": "second-msg"}), "other-scope")
                    interjection = EventEnvelope(event_kind=EventKind.USER_MESSAGE, source_kind="channel",
                        event_id="interjected", payload={"text": "Please keep the summary concise."})
                    for item in (interjection, EventEnvelope(event_kind=EventKind.USER_MESSAGE, source_kind="channel",
                            event_id="interjected-again", payload={"text": "Include both note titles."})):
                        assert owner.post_user(bridge, ChannelEnvelope(item, second_binding.endpoint,
                            second_binding.response_handle, second_binding)) == "queued"
                    owner.tool_release.set()
                await asyncio.wait_for(owner.closed.wait(), 20)
                await until(bridge, lambda view: view["phase"] == "idle")
            if mode == "provider_failure":
                generation, = [result for op, _, result in actual if op == "generate"]
                assert generation.get("failure_text"), actual
                assert not any(op in {"accept", "invoke"} for op, _, _ in actual)
            else:
                assert [op for op, _, _ in actual if op == "generate"] == ["generate", "generate"], actual
                assert [args[-1] for op, args, result in actual if op == "invoke" and result["tool_ok"]] == ["call_1", "call_2"]
            assert len(replies) == 1 and actual[-1][2]["memory"] == "closed", actual
            assert not owner._users and not owner._background and owner._active is None
            turns = session.ports.history_snapshot()
            if mode == "compact":
                assert [result["kind"] for op, _, result in actual if op == "compact"] == ["installed"], actual
                assert "native installed continuity" in repr(memory.history_root.left_messages())
                assert memory.history_root.last_run.phase.value == "committed"
                turn = next(item for item in turns if item["turn_id"] == "msg")
            else:
                turn, = turns
            assert turn["state"] == "settled"
            if background:
                assert turn["messages"][0]["semantic_kind"] == "runtime_context_artifact"
                assert turn["messages"][0]["metadata"]["opening_turn_id"] == "opening-turn"
            if mode == "interjection":
                merged, = (message for message in turn["messages"] if message["semantic_kind"] == "user_interjection")
                assert "".join(part["text"] for part in merged["parts"] if part["kind"] == "text") == (
                    "Please keep the summary concise.\n\nInclude both note titles.")
                assert [result["acknowledged_prefix"] for op, _, result in actual if op == "interject"] == [2]
            assert session.ports.journal.read() is not None
            # The outbox used the immutable initiating response handle.
            queued = [*session.ports.outbox.outbox, *(delivery.item
                for hub in session.ports.outbox.endpoint_hubs.values() for delivery in hub.buffer)]
            if mode == "stream":
                from pal.shared import ChannelStreamUpdateKind
                streams = [*session.ports.outbox.stream_update_outbox, *queued]
                assert any(getattr(item, "update_id", None) == replies[0]
                           and item.response_handle == binding.response_handle for item in streams)
                updates = [item.update for item in streams if hasattr(item, "update")]
                terminals = [update for update in updates if update.kind == ChannelStreamUpdateKind.DONE]
                assert len(terminals) == 2 and terminals[0].finish_reason == "tool_calls"
                assert not any(getattr(item, "reply_id", None) == replies[0] for item in queued)
            else:
                assert any(getattr(item, "reply_id", None) == replies[0]
                           and item.response_handle == binding.response_handle for item in queued)
            if mode == "interjection":
                assert any(getattr(item, "response_handle", None) == second_binding.response_handle
                           and "Message added to the active conversation" in getattr(item, "text", "") for item in queued)
        finally:
            owner.tool_release.set()
            report = await asyncio.wait_for(bridge.close(), 10)
            owner.release_unadmitted_inputs()
            assert report["clean"], (report, actual)
    try:
        asyncio.run(run())
    finally:
        session.shutdown()


def test_live_background_receipt_capacity_and_shutdown_refusal(native_module):
    import select
    session = native_module.LiveSession(1, 1, False, True)
    assert session.barrier("hold", True) == "queued"
    for _ in range(10):
        assert select.select([session.wake_fd()], [], [], 5)[0]
        session.drain_json()
        if json.loads(session.snapshot_json())["barriers"] == ["hold"]:
            break
    assert session.offer_background("first", "1") == "queued"
    assert session.offer_background("duplicate", "1") == "invalid"
    assert session.offer_background("second", "2") == "full"
    session.request_stop()
    seen = []
    for _ in range(10):
        assert select.select([session.wake_fd()], [], [], 5)[0]
        notices = json.loads(session.drain_json()); seen.extend(notices)
        if any(item["type"] == "stopped" for item in notices):
            break
    receipts = [item for item in seen if item["type"] == "background"]
    assert len(receipts) == 1 and receipts[0]["reference"] == "1" and receipts[0]["status"] == "refused"
    assert receipts[0]["reason"] in {"barrier", "closing"}
    assert json.loads(session.join_json())["clean"]
    assert session.offer_background("after", "3") == "closed"


def test_unjoined_portal_session_destruction_does_not_wait_for_python(native_module):
    import subprocess
    # A subprocess gives the destructor its own bounded observation; no native
    # worker may wait for an unavailable interpreter after owner destruction.
    code = '''
import gc, json, select, os
from _pal_native_resident import LiveSession
s=LiveSession(4, 4, False, True)
assert s.post_user("msg","text","route") == "queued"
while True:
    assert select.select([s.wake_fd()],[],[],3)[0]
    if any(n["type"]=="effect" for n in json.loads(s.drain_json())): break
# The effect is exposed but deliberately never settled by Python.
fd=s.wake_fd()
del s
gc.collect()
try:
    os.fstat(fd)
except OSError:
    pass
else:
    raise AssertionError("native session retained its wake descriptor")
print("destroyed")
'''
    module_path = str(Path(native_module.__file__).parent)
    ran = subprocess.run([sys.executable, "-c", code], env={**os.environ,
        "PYTHONPATH": module_path + os.pathsep + os.environ.get("PYTHONPATH", "")},
        capture_output=True, text=True, timeout=10)
    assert ran.returncode == 0 and "destroyed" in ran.stdout, ran.stdout + ran.stderr


def test_real_package_source_joins_through_native_observation_port(native_module):
    from pal.execution import register_with_core
    from pal.memory.service import MemoryService
    from pal.packages.notifications import PackageCompletionSource
    from tests.core_factory import build_core

    async def run():
        # Existing CoreControlRuntime is used here only as a registered test
        # port for the real package source; it never schedules a Python turn.
        core = build_core()
        register_with_core(core.context)
        core.context.port_registry["memory:memory"] = MemoryService()
        owner = AsyncOwner(); owner.generate_release.clear(); owner.close_release.clear()
        bridge = NativeResidentBridge(owner, module_registry=core.context.module_registry)
        host = core.control_runtime
        bound = observation().delivery_binding
        host.delivery_binding_for_turn = lambda turn_id: bound
        host.can_start_background_turn = lambda **_kw: bridge.snapshot()["background_admission"] == "eligible"
        host.offer_background_observation = bridge.offer_background_observation
        host.notify_ready = lambda: None
        source = PackageCompletionSource(core.context)
        try:
            notify = source.notifier("initiating-turn")
            assert notify is not None
            notify({"job_id": "native-source", "status": "ready"})
            event, = source.drain(core.context)
            await asyncio.wait_for(source.handle(event, core.context), 5)
            await asyncio.wait_for(owner.generating.wait(), 5)
            completion, = source.tasks
            assert owner.refs and not core.state.turn_tasks and core.state.scheduler.state.owner is None
            source.close()
            await asyncio.wait_for(owner.closed.wait(), 5)
            assert not completion.done() and source.tasks == {completion}
            owner.close_release.set()
            assert (await asyncio.wait_for(completion, 5)).status == "interrupted"
            await asyncio.sleep(0)
            assert not source.tasks and not source.pending and not owner.refs
        finally:
            source.close(); owner.generate_release.set(); owner.close_release.set()
            assert (await asyncio.wait_for(bridge.close(), 5))["clean"]
            core.close()
            core.context.execution_runtime.shutdown()
    asyncio.run(run())


def test_opening_event_reads_on_demand_and_preserves_copy_contracts():
    from copy import deepcopy
    from dataclasses import asdict, replace
    import pickle

    calls = []
    original = EventEnvelope("user_message", "channel", {"text": "hello"}, "corr", "stamp", "event")
    def read():
        calls.append(1)
        if len(calls) == 1:
            raise RuntimeError("body unavailable")
        return original.payload

    event = EventEnvelope.from_payload_reader("user_message", "channel", read, "corr", "stamp", "event")
    assert event.event_id == original.event_id and not calls
    with pytest.raises(RuntimeError, match="body unavailable"):
        _ = event.payload
    assert pickle.loads(pickle.dumps(event)) == original
    assert event == deepcopy(event) == replace(event) == original
    assert asdict(event) == asdict(original) and event.payload is original.payload
    assert len(calls) == 2
