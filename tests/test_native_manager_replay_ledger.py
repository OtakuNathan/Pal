"""Independent reference and native Manager receipt data comparisons."""
from __future__ import annotations

from random import Random
from threading import Thread

import pytest

from tests.legacy_host.role.llm_proxy import LLMProxyError
from tests.legacy_host.role.manager_replay_ledger import ReplayLedger
from tests.test_native_live_bridge import native_module  # noqa: F401


def test_native_manager_replay_matches_independent_portable_ledger(native_module):
    native, portable = ReplayLedger.native(native_module, 5), ReplayLedger.portable(5)
    rng = Random(32)
    scopes = ("a", "b", "c")
    identities = ("one", "two", "three", "four", "five", "six")
    proofs = ("p1", "p2", "p3", "p4", "p5")

    def result(owner, operation, arguments):
        try:
            return ("ok", getattr(owner, operation)(*arguments))
        except LLMProxyError as error:
            return ("refused", str(error), error.kind, error.provider_started)

    for _ in range(350):
        operation = rng.choice(("seeded", "seed", "remember", "verify", "reserve", "join", "retain", "clear"))
        scope = rng.choice(scopes)
        identity = rng.choice(identities)
        values = tuple(rng.choice(proofs) for _ in range(rng.randrange(4)))
        arguments = {
            "seeded": (scope,), "seed": (scope, values), "remember": (scope, rng.choice(proofs)),
            "verify": (scope, values), "reserve": (identity, scope), "join": (identity,),
            "retain": (tuple(rng.choice(scopes) for _ in range(rng.randrange(4))),), "clear": (),
        }[operation]
        assert result(native, operation, arguments) == result(portable, operation, arguments)
        assert native.stats() == portable.stats()


def test_native_manager_replay_active_scope_pin_and_exact_join(native_module):
    ledger = ReplayLedger.native(native_module, 2)
    ledger.seed("scope", ("proof", "proof"))
    ledger.reserve("identity", "scope")
    ledger.retain(())
    assert ledger.stats() == (1, 1, 1)
    assert ledger.seeded("scope")
    ledger.verify("scope", ("proof",))
    with pytest.raises(LLMProxyError, match="no Manager-owned receipt"):
        ledger.verify("other", ("proof",))
    with pytest.raises(LLMProxyError, match="already used") as duplicate:
        ledger.reserve("identity", "other")
    assert duplicate.value.kind == "request_replay"
    with pytest.raises(LLMProxyError, match="capacity exhausted") as full:
        ledger.seed("other", ("new1", "new2"))
    assert not full.value.provider_started
    assert not ledger.seeded("other")
    assert ledger.stats() == (1, 1, 1)
    with pytest.raises(LLMProxyError, match="active"):
        ledger.clear()
    ledger.remember("scope", "new1")
    with pytest.raises(LLMProxyError, match="capacity exhausted") as observed:
        ledger.remember("scope", "new2")
    assert observed.value.kind == "local_state" and observed.value.provider_started
    ledger.join("identity")
    with pytest.raises(LLMProxyError, match="invalid_join"):
        ledger.join("identity")
    ledger.retain(("scope",))
    assert ledger.stats() == (1, 0, 2)
    ledger.retain(())
    assert ledger.stats() == (0, 0, 0)
    ledger.reserve("identity", "other")
    ledger.join("identity")
    ledger.clear()
    assert ledger.stats() == (0, 0, 0)


def test_native_manager_replay_refuses_wrong_thread_and_missing_contract(native_module, monkeypatch):
    ledger = ReplayLedger.native(native_module)
    errors = []

    def other():
        try:
            ledger.seed("scope", ("proof",))
        except LLMProxyError as error:
            errors.append(str(error))

    worker = Thread(target=other)
    worker.start()
    worker.join(5)
    assert not worker.is_alive()
    assert errors == ["semantic replay ledger seed refused: wrong_thread"]
    assert ledger.stats() == (0, 0, 0)
    monkeypatch.setattr(native_module, "MANAGER_REPLAY_LEDGER_ENABLED", 0)
    with pytest.raises(RuntimeError, match="native Manager replay ledger contract unavailable"):
        ReplayLedger.native(native_module)
