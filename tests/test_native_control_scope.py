"""The native human scope contract retains the exact legacy identity codec."""
from __future__ import annotations

import pytest
from hypothesis import HealthCheck, given, settings, strategies as st

from pal.control.native_scope import NativeControlScope
from pal.control.routing import derive_control_scope_key, route_from_channel_envelope
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.mark.parametrize("target,payload", [
    ({"control_scope_key": "  房间\u3000A  ", "scope_key": "ignored"}, {"session_id": "unrelated"}),
    ({"scope_key": "  fallback "}, {"control_scope_key": "not trusted as explicit"}),
    ({"session_id": "old", "user_id": 123}, {"session_id": "new"}),
    ({"session_id": True}, {"session_id": False}),
    ({"session_id": "old"}, {"session_id": None, "request_id": "ignored"}),
    ({"opaque": 2**140, "茶": "😀"}, {"flag": True, "message_id": "ignored"}),
    ({"nested": {"opaque": 2**100}}, {"request_id": "ignored"}),
    ({"\x7f": "\x1c\x7f", "é": 2**120, "𠀀": -2**90}, {"f": -0.0}),
    ({"f": float("inf"), "n": float("nan"), "negative": -float("inf")}, {}),
    ({1: "old", "1": "second"}, {1: "updated first", "ordinary": True}),
    ({"data": "\ud800"}, {}),
    ({"session_id": "茶" * 180}, {"user_id": [1, 2]}),
])
def test_native_scope_exact_examples(native_module, target, payload):
    native = NativeControlScope(native_module)
    args = dict(endpoint_id=" socket\u00a0 A ", channel_kind="fixture",
                reply_target=target, payload=payload)
    assert native(**args) == derive_control_scope_key(**args)


_keys = st.sampled_from(["control_scope_key", "scope_key", "conversation_id", "session_id",
                         "room_id", "channel_id", "user_id", "account_id", "request_id",
                         "callback_id", "message_id", "interaction_id", "event_id", "opaque", "茶", "😀", "x\x7f"])
_values = st.one_of(st.none(), st.booleans(), st.integers(min_value=-(2**160), max_value=2**160),
                    st.floats(allow_nan=True, allow_infinity=True),
                    st.text(alphabet=st.sampled_from(list("ab茶😀 \u3000\u00a0\x1c\x7f\n\t")), max_size=180),
                    st.lists(st.integers(), max_size=3))
_maps = st.dictionaries(_keys, _values, max_size=12)


@settings(max_examples=320, deadline=None, suppress_health_check=[HealthCheck.function_scoped_fixture])
@given(target=_maps, payload=_maps, endpoint=st.text(max_size=180))
def test_native_scope_generated_parity(native_module, target, payload, endpoint):
    native = NativeControlScope(native_module)
    args = dict(endpoint_id=endpoint, channel_kind="fixture", reply_target=target, payload=payload)
    assert native(**args) == derive_control_scope_key(**args)


def test_named_identity_never_requests_unrelated_scalar_serialization(native_module, monkeypatch):
    def forbidden(*args):
        pytest.fail("named human route inspected unrelated scalar payload")
    monkeypatch.setattr("pal.control.native_scope._scalars", forbidden)
    native = NativeControlScope(native_module)
    assert native(endpoint_id="local", channel_kind="fixture", reply_target={"session_id": "session"},
                  payload={"text": "large unrelated input" * 5000}) == "channel:local:session_id=session"
    assert native(endpoint_id="local", channel_kind="fixture", reply_target={"control_scope_key": "explicit"}) == "explicit"


def test_native_scope_preserves_actual_opening_binding(native_module):
    from pal.channel.ingress import ChannelIngressCompiler
    from pal.foundation import EventEnvelope
    from pal.shared import EventKind, SourceKind
    from pal.shared.agent_io import ChannelEnvelope, EndpointConfig, ResponseHandle

    native = NativeControlScope(native_module)
    event = EventEnvelope(event_kind=EventKind.USER_MESSAGE, source_kind=SourceKind.CHANNEL,
                          payload={"text": "arbitrary user body", "session_id": "payload"})
    envelope = ChannelEnvelope(event, EndpointConfig("local", "socket", "binding"),
                               ResponseHandle("local", {"session_id": "target", "user_id": 123}))
    compiled = ChannelIngressCompiler(scope_resolver=native).compile(envelope)
    binding = compiled.opening_delivery_binding
    assert binding is not None
    assert binding.control_scope_key == "channel:local:session_id=payload,user_id=123"
    assert route_from_channel_envelope(compiled, scope_resolver=native).control_scope_key == binding.control_scope_key
    assert "session_id" not in compiled.event.payload.metadata


def test_scope_matches_pinned_independent_python_process(native_module):
    import json
    import os
    from pathlib import Path
    import random
    import subprocess
    import sys

    configured = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not configured:
        pytest.skip("pinned independent legacy checkout required")
    legacy = Path(configured).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    rng = random.Random(705)
    keys = ("control_scope_key", "scope_key", "session_id", "user_id", "room_id", "request_id",
            "message_id", "private", "茶", "😀", "δ", "x\x7f")
    values = (None, False, True, "  空格\u3000A ", 2**144, -(2**155), -0.0, 1.2e-30,
              {"opaque": 2**120}, ["茶", 5], "😀" * 180)
    cases = []
    for _ in range(240):
        cases.append({"endpoint_id": rng.choice(("socket A", "茶", "")), "channel_kind": "fixture",
                      "reply_target": {key: rng.choice(values) for key in rng.sample(keys, rng.randrange(7))},
                      "payload": {key: rng.choice(values) for key in rng.sample(keys, rng.randrange(7))}})
    oracle = subprocess.run([sys.executable, "-c", """
import json, sys
from pal.control.routing import derive_control_scope_key
print(json.dumps([derive_control_scope_key(**case) for case in json.load(sys.stdin)]))
"""], cwd=legacy, env={**os.environ, "PYTHONPATH": str(legacy / "src")}, input=json.dumps(cases),
        capture_output=True, text=True, timeout=30)
    assert oracle.returncode == 0, oracle.stderr
    native = NativeControlScope(native_module)
    assert [native(**case) for case in cases] == json.loads(oracle.stdout)
