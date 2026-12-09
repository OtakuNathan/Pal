"""Compare native control grammar against the legacy parser, not examples alone."""
from __future__ import annotations

import pytest
from hypothesis import HealthCheck, given, settings, strategies as st

from pal.control.contracts import ControlEvent, ControlRoute
from pal.control.native_lexer import NativeCommandLexer
from pal.control.service import ControlPlane
from pal.shared import EventKind, SourceKind
from tests.test_native_live_bridge import native_module  # noqa: F401


def _compare(module, payload):
    event = ControlEvent(
        event_kind=EventKind.SLASH_COMMAND,
        source_kind=SourceKind.CHANNEL,
        payload=payload,
        route=ControlRoute("fixture", "fixture", control_scope_key="human"),
    )
    legacy = ControlPlane()
    native = ControlPlane(lexer=NativeCommandLexer(module))
    assert native._parse_invocation(event) == legacy._parse_invocation(event)


@pytest.mark.parametrize("text", [
    "/", "", " /MODEL@PalBot  deepseek ", '/model "a b" c', "/btw   原文\t保留",
    "/unknown \"unterminated", "/unknown 'unterminated", "/unknown \\",
    r'/model "a\q" "a\\b" "a\"b"', "/a\u00a0b", "/a\v b", "/a '' \" \"",
    "/'x'Y@bot", "/K", "/ΣΟΣ@pal", "/ /Foo", '/"" test', "/a\x00b",
    "/unknown\u3000'\"x", "/a # literal",
])
def test_control_lexer_text_parity(native_module, text):
    _compare(native_module, {"text": text})


# The module fixture only exposes immutable extension functions; each example creates fresh planes.
@settings(max_examples=500, deadline=None, suppress_health_check=[HealthCheck.function_scoped_fixture])
@given(text=st.text(alphabet=st.sampled_from(list("abcABC /@'\"\\#\n\t\r\v\x00\u3000\u00a0你好ΣK")), max_size=160))
def test_control_lexer_generated_text_parity(native_module, text):
    _compare(native_module, {"text": text})


@pytest.mark.parametrize("payload", [
    {"command": " /MoDeL@PalBot ", "argv": ["a b", " ", 0, False, 7]},
    {"command_name": "FOO", "argv": [], "raw_text": " /foo "},
    {"command_name": "FOO", "argv": ["a"], "text": "  /foo \"a\" "},
    {"command_name": "  ", "argv": [], "text": "/model"},
    {"command": "K", "argv": [" 你好 ", "\u3000"]},
])
def test_control_lexer_structured_parity(native_module, payload):
    _compare(native_module, payload)


@pytest.mark.parametrize("text,explicit", [(" /status ", False), ("model", True), ("hello", False), ("\u3000/model", False)])
def test_native_control_candidate(native_module, text, explicit):
    assert NativeCommandLexer(native_module).candidate(text, explicit) == (explicit or text.strip().startswith("/"))


def test_channel_ingress_classifies_only_human_user_text(native_module):
    from pal.channel.ingress import ChannelIngressCompiler
    from pal.channel.runtime import ChannelRuntime
    from pal.foundation import EventEnvelope
    from pal.shared import ChannelEnvelope, EndpointConfig, ResponseHandle

    calls = []
    lexer = NativeCommandLexer(native_module)

    def classify(text, explicit):
        calls.append((text, explicit))
        return lexer.candidate(text, explicit)

    runtime = ChannelRuntime(ingress_compiler=ChannelIngressCompiler(), control_candidate=classify)
    endpoint = EndpointConfig("fixture", "fixture", "fixture")
    response = ResponseHandle("fixture", {"session_id": "human"})

    def offer(event_kind, source, text):
        envelope = ChannelEnvelope(EventEnvelope(event_kind=event_kind, source_kind=source,
                                                 payload={"text": text}), endpoint, response)
        runtime.emit(envelope)
        return runtime.inbox[-1]

    control = offer(EventKind.USER_MESSAGE, SourceKind.CHANNEL, " /status ")
    assert control.event_kind == EventKind.SLASH_COMMAND
    assert control.payload.event.event_kind == EventKind.SLASH_COMMAND
    assert control.payload.response_handle == response
    assert control.payload.event.payload.text == "/status"
    ordinary = offer(EventKind.USER_MESSAGE, SourceKind.CHANNEL, "hello")
    assert ordinary.event_kind == EventKind.USER_MESSAGE
    # Internal observations and tool/model-produced text cannot enter the
    # human text classifier, even if their content looks like a command.
    notice = offer(EventKind.BUNSHIN_PROGRESS, SourceKind.BUNSHIN, "/status")
    assert notice.event_kind == EventKind.BUNSHIN_PROGRESS
    nonhuman = offer(EventKind.USER_MESSAGE, SourceKind.BUNSHIN, "/status")
    assert nonhuman.event_kind == EventKind.USER_MESSAGE
    assert calls == [("/status", False), ("hello", False)]


def test_native_event_grammar_refuses_non_human_slash(native_module):
    lexer = NativeCommandLexer(native_module)
    assert lexer.event(EventKind.SLASH_COMMAND, SourceKind.CHANNEL, {"text": "/status"}) == ("status", (), "/status")
    assert lexer.event(EventKind.SLASH_COMMAND, SourceKind.BUNSHIN, {"text": "/status"}) is None
    assert lexer.event(EventKind.USER_MESSAGE, SourceKind.CHANNEL, {"text": "/status"}) is None
    assert lexer.event(EventKind.SLASH_COMMAND, SourceKind.CONTROL, {"command_name": "status", "argv": []}) is None
