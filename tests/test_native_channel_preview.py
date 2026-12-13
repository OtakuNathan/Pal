"""Preserve Python preview delivery and suffix semantics over native storage."""
import asyncio
from types import SimpleNamespace

import pytest

from pal.core.channel_preview import PortableChannelPreview
from tests.legacy_host.native_effects import NativeRoundEffects
from tests.legacy_host.turn_executor import TurnExecutor
from pal.core.turns import ExternalTurnContext
from pal.llm.ir import LLMResponseDeltaKind
from pal.shared import ChannelStreamUpdateKind, RuntimeStatus
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def preview_type(native_module):
    if not getattr(native_module, "CHANNEL_PREVIEW_ENABLED", False):
        pytest.skip("requires the channel preview ABI")
    return native_module.ChannelPreview


def test_native_preview_keeps_unicode_offsets_and_cold_text(preview_type):
    native, portable = preview_type(65536), PortableChannelPreview()
    for chunks in (("a", "é", "中", "😏", "\0", "\ud800", "e\u0301"), ("😏", "a", "中"), ("", "a", "")):
        for chunk in chunks:
            before = portable.text()
            for prefix in (native, portable):
                prefix.reserve(chunk)
                assert prefix.text() == before
                prefix.append_reserved(chunk)
            shown = before + chunk
            assert native.text() == portable.text() == shown
            for final in ("", shown, shown+"x", shown+"😏", shown[:-1], "!"+shown, shown[::-1]):
                assert native.matched(final) == portable.matched(final)
                assert final[native.matched(final):] == (final[len(shown):] if final.startswith(shown) else final)
        assert native.has_text() and portable.has_text()
        native.clear()
        portable.clear()
        assert native.text() == "" and not native.has_text()


def test_preview_admission_fails_before_channel_io(preview_type):
    ctx = ExternalTurnContext(turn_id="T", correlation_id="T", channel_preview_text="seed")
    assert ctx.channel_preview_text == "seed"
    ctx.channel_preview = preview_type(4)
    ctx.channel_preview_text = "ab"
    with pytest.raises(MemoryError):
        ctx.channel_preview.reserve("😏")
    with pytest.raises(RuntimeError, match="reserved"):
        ctx.channel_preview.append_reserved("abc")
    assert ctx.channel_preview_text == "ab"
    ctx.channel_stream_active = True
    ctx.delivery_binding = object()
    calls = []
    async def queue(binding, update):
        calls.append(update.kind)
        assert ctx.channel_preview_text == "ab"
        if update.text == "c":
            raise RuntimeError("channel refused preview")
        return "queued"
    host = SimpleNamespace(_agent_output_port=lambda: SimpleNamespace(queue_stream_update=queue),
                           _call_output_port_async=lambda fn, *args: fn(*args))
    async def present(text, kind=LLMResponseDeltaKind.TEXT):
        await TurnExecutor._preview_ir_stream_update(host, ctx, SimpleNamespace(delta_kind=kind, text_delta=text))
    async def run():
        with pytest.raises(MemoryError):
            await present("😏")
        assert not calls
        with pytest.raises(RuntimeError, match="channel refused"):
            await present("c")
        assert ctx.channel_preview_text == "ab"
        await present("reason", LLMResponseDeltaKind.REASONING)
        assert ctx.channel_preview_text == "ab"
        await present("c2")
        assert ctx.channel_preview_text == "abc2"
    asyncio.run(run())


@pytest.mark.parametrize("shown,accepted,missing", [
    ("a中", "a中😏", "😏"), ("a中", "a中", ""), ("preview", "different", "different"),
    ("longer", "long", "long"), ("", "state frame only", "state frame only"),
])
def test_terminal_publishes_identical_channel_updates(preview_type, shown, accepted, missing):
    async def run(prefix):
        ctx = ExternalTurnContext(turn_id="T", correlation_id="T")
        ctx.channel_preview = prefix
        ctx.channel_preview_text = shown
        calls = []
        async def deliver(_, effect):
            calls.append((effect.update.kind, effect.update.text))
            return SimpleNamespace(status=RuntimeStatus.QUEUED, payload={"update_id": "terminal"})
        host = SimpleNamespace(executor=SimpleNamespace(execute_turn_effect_async=deliver))
        assert await NativeRoundEffects._publish_accepted_stream(host, ctx, accepted, "stop") == "terminal"
        assert not ctx.channel_preview.has_text() and ctx.channel_stream_terminal_text == accepted.strip()
        return calls
    expected = [(ChannelStreamUpdateKind.TEXT_DELTA, missing)] if missing else []
    expected.append((ChannelStreamUpdateKind.DONE, accepted))
    assert asyncio.run(run(preview_type(4096))) == asyncio.run(run(PortableChannelPreview())) == expected
