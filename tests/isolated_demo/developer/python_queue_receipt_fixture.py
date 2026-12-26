"""A process-local fake facet for the native language bridge driver."""

import sys

_callbacks = {}
_observed = []


def install():
    assert not _callbacks
    _observed.clear()
    sys.modules["pal.execution.native_tool_facet"] = sys.modules[__name__]


def open_installed_tool_facet(root, provider, services):
    assert root and provider == ""
    assert services == (
        ("base", "1.0.0", True, (), False, False),
        ("extension", "2.0.0", True, ("base",), True, False, True),
    )
    assert services[0][2] is True and services[1][-1] is True
    return 0


def tool_observation_binding(root):
    return -1, ""


def start_control_generation(root, generation, wire, complete):
    assert root and generation == 7 and wire not in _callbacks
    _callbacks[wire] = complete
    if wire == "twice":
        _observed.extend((complete("original"), complete("duplicate")))
    elif wire == "malformed":
        _observed.extend((complete(123), complete("retry")))
    return 0


def lifecycle_tool_facet(root, kind, turn, endpoint, channel, target, scope, destinations):
    assert (kind, turn) == (1, "turn")
    assert (endpoint, channel, target, scope, destinations) == ("", "", "", "", ())
    return 0


def close_tool_facet(root):
    _observed.extend((_callbacks["twice"]("expired"), _callbacks["later"]("settled")))
    _callbacks.clear()
    return 0


def verify():
    assert _observed == [True, False, False, False, False, True]
    assert all(type(value) is bool for value in _observed)
    assert not _callbacks


def _unused(*args):
    raise AssertionError("Unexpected facet operation")


describe_tool_facet = stage_tool_binding = start_release_tool_generation = _unused
start_tool_invocation_v2 = start_tool_delivery = _unused
