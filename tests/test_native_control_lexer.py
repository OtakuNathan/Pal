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


def test_native_interaction_dispatch_preserves_detached_values(native_module, monkeypatch):
    from pal.control.contracts import InteractionResult
    import pal.control.service as service

    class Opaque:
        def __str__(self):
            pytest.fail("opaque argument value must not be materialized")

    opaque = Opaque()
    route = ControlRoute(endpoint_id="socket", channel_kind="fixture", control_scope_key="user")
    native = ControlPlane(lexer=NativeCommandLexer(native_module))
    portable = ControlPlane()
    payloads = (
        {"action_kind": "　inspect ", "target_scope": "", "target_id": "  exact  ", "notes": " note ",
         "requires_user_confirmation": True, "args": {"action_kind": "opaque", "wide": 2**180,
          "untyped": opaque, "interaction_origin": "untrusted", "interaction_id": "wrong",
          "interaction_kind": "wrong"}},
        {"action_kind": "inspect", "target_scope": " model ", "target_id": 0, "args": [],
         4: opaque, "茶": {"wide": 2**170}, "\ud800": opaque, "interaction_id": "wrong", "notes": False},
        {"action_kind": "", "target_scope": "control"},
        {"action_kind": "inspect", "target_scope": "　 "},
    )
    observations = []
    for payload in payloads:
        received = InteractionResult("actual-id", "actual-kind", "　control.action.dispatch\t", payload, route)
        observations.append((received, portable.handle_interaction(received)))
    monkeypatch.setattr(service, "_action_from_payload", lambda *a, **k: pytest.fail("portable interaction parser entered"))
    for received, expected in observations:
        assert native.handle_interaction(received) == expected
    action = native.handle_interaction(observations[0][0])
    assert action is not None and action.route is route and action.requires_user_confirmation
    assert action.args["untyped"] is opaque
    assert action.args["interaction_id"] == "actual-id"
    assert action.args["interaction_kind"] == "actual-kind"
    assert action.args["interaction_origin"] == "button"
    assert action.trusted_actor == "" and action.native_action_binding is None


_interaction_fields = st.sampled_from(["action_kind", "target_scope", "target_id", "notes", "requires_user_confirmation",
                                      "args", "interaction_id", "interaction_kind", "interaction_origin", "value", "茶", ""])
_interaction_scalar = st.one_of(st.none(), st.booleans(), st.integers(min_value=-2**170, max_value=2**170),
                                st.text(alphabet=list("abc /茶😀\t\n　\x1c"), max_size=24))
_interaction_args = st.dictionaries(_interaction_fields, _interaction_scalar, max_size=6)


@settings(max_examples=300, deadline=None, suppress_health_check=[HealthCheck.function_scoped_fixture])
@given(payload=st.dictionaries(_interaction_fields, st.one_of(_interaction_scalar, _interaction_args), max_size=10),
       key=st.sampled_from(["control.action.dispatch", "　control.action.dispatch ", "unknown", " CONTROL.ACTION.DISPATCH "]))
def test_native_interaction_dispatch_generated_parity(native_module, payload, key):
    from pal.control.contracts import InteractionResult

    received = InteractionResult("button-id", "fixture", key, payload)
    assert ControlPlane(lexer=NativeCommandLexer(native_module)).handle_interaction(received) == ControlPlane().handle_interaction(received)


def test_native_interaction_registered_parser_and_command_keep_existing_routes(native_module):
    from pal.control.contracts import ControlAction, ControlCommandSpec, ControlInteractionSpec, InteractionResult
    from pal.control.native_routes import ControlRouteKind, NativeCommandRegistry, NativeControlRoutes

    owner = NativeControlRoutes(native_module)
    lexer = NativeCommandLexer(native_module)
    native = ControlPlane(registry=NativeCommandRegistry(owner, lexer), lexer=lexer)
    portable = ControlPlane()
    route = ControlRoute(endpoint_id="socket", channel_kind="fixture", control_scope_key="user")
    calls = []

    def button(receipt):
        calls.append(receipt)
        return ControlAction("inspect", "fixture", args={"marker": receipt.action_args["value"]})

    def command(invocation):
        return ControlAction("inspect", "fixture", args={"argv": invocation.argv, "source": invocation.source_kind})

    commands = (ControlCommandSpec("inspect", command, aliases=("view",)),)
    interactions = (ControlInteractionSpec("fixture.button", button),)
    mount = owner.install("fixture", commands, interactions, {})
    assert mount is not None
    lease = portable.install_commands("fixture", commands, interactions=interactions)
    try:
        cases = [
            InteractionResult("a", "fixture", "　fixture.button ", {"value": 2**120}, route),
            InteractionResult("b", "fixture", "control.command.run", {"command_name": " /VIEW@Pal ", "argv": ["  exact  ", 3]}, route),
            InteractionResult("c", "fixture", "control.command.run", {"command_name": "missing"}, route),
        ]
        for received in cases:
            assert native.handle_interaction(received) == portable.handle_interaction(received)
        assert calls == [cases[0], cases[0]]
        owner.withdraw(mount)
        lease.close()
        assert native.handle_interaction(cases[0]) == portable.handle_interaction(cases[0])
    finally:
        # Exact owner retirement is idempotent at the facade boundary.
        if owner.resolve(ControlRouteKind.INTERACTION, "fixture.button") is not None:
            owner.withdraw(mount)
        lease.close()


def test_interaction_grammar_matches_pinned_independent_python_process(native_module):
    from dataclasses import asdict
    import json
    import os
    from pathlib import Path
    import random
    import subprocess
    import sys

    from pal.control.contracts import InteractionResult

    configured = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not configured:
        pytest.skip("pinned independent legacy checkout required")
    legacy = Path(configured).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    rng = random.Random(706)
    keys = ("action_kind", "target_scope", "target_id", "notes", "requires_user_confirmation", "args",
            "interaction_id", "interaction_kind", "interaction_origin", "payload", "茶")
    values = (None, False, True, "　value ", 2**140, -(2**140), "", "　", {"opaque": 2**120}, ["茶", 5])
    cases = []
    for _ in range(240):
        payload = {key: rng.choice(values) for key in rng.sample(keys, rng.randrange(len(keys) + 1))}
        cases.append({"interaction_id": "button", "interaction_kind": "fixture",
                      "action_key": rng.choice(("control.action.dispatch", "　control.action.dispatch ", "unknown")),
                      "action_args": payload})
    oracle = subprocess.run([sys.executable, "-c", """
from dataclasses import asdict
import json, sys
from pal.control.contracts import InteractionResult
from pal.control.service import ControlPlane
plane = ControlPlane()
print(json.dumps([asdict(plane.handle_interaction(InteractionResult(**case))) for case in json.load(sys.stdin)]))
"""], cwd=legacy, env={**os.environ, "PYTHONPATH": str(legacy / "src")}, input=json.dumps(cases),
        capture_output=True, text=True, timeout=30)
    assert oracle.returncode == 0, oracle.stderr
    native = ControlPlane(lexer=NativeCommandLexer(native_module))
    actual = [asdict(native.handle_interaction(InteractionResult(**case))) for case in cases]
    # No owner-issued native mount/slot exists in the legacy DTO.
    for result in actual:
        result.pop("native_action_binding", None)
    expected = json.loads(oracle.stdout)
    for result in expected:
        result.pop("native_action_binding", None)
    assert json.loads(json.dumps(actual)) == expected


def test_native_interaction_grammar_required_at_cold_binding(native_module):
    from types import SimpleNamespace

    declarations = vars(native_module).copy()
    declarations.pop("decode_interaction_dispatch")
    with pytest.raises(RuntimeError, match="native human-control lexer unavailable"):
        NativeCommandLexer(SimpleNamespace(**declarations))
    declarations["decode_interaction_dispatch"] = native_module.decode_interaction_dispatch
    declarations["CONTROL_INTERACTION_GRAMMAR_ENABLED"] = 0
    with pytest.raises(RuntimeError, match="native human-control lexer unavailable"):
        NativeCommandLexer(SimpleNamespace(**declarations))
