"""Native paid-cache policy and exact detached heartbeat settlement."""
from dataclasses import replace
from types import SimpleNamespace

import pytest

from pal.llm import cache_keepalive
from pal.llm.cache_capabilities import KeepaliveProfile
from pal.llm.cache_keepalive import CacheKeepalive, NativeAnthropicKeepaliveMaterial, NativeCacheKeepalive
from pal.llm.native_anthropic_evidence import NativeKeepaliveToken
from pal.llm.native_model_service import NativeModelHost
from pal.llm.shapes.base import EncodedRequest
from tests.test_cache_keepalive import usage
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.mark.parametrize("read,write", [(.05, 1.25), (.1, 1.), (.1, 1.25), (.1, 2.)])
@pytest.mark.parametrize("case", ["renew", "missing", "provider", "write", "removed", "detached", "expired"])
def test_native_keepalive_account_matches_portable(native_module, monkeypatch, read, write, case):
    host = NativeModelHost(native_module)
    clock = [100.]
    monkeypatch.setattr(cache_keepalive, "time", SimpleNamespace(monotonic=lambda: clock[0]))
    native = NativeCacheKeepalive(host)
    portable = CacheKeepalive()
    profile = KeepaliveProfile(read, write, 5., 1800, 16, 2.)
    carrier = NativeAnthropicKeepaliveMaterial(NativeKeepaliveToken(1))

    def capture(book, epoch="epoch"):
        extra = {"native": carrier} if book is native else {"encoded": EncodedRequest({"input": ["fixture"]})}
        return book.capture(epoch=epoch, endpoint_id="endpoint", binding="binding", scope_key="scope", turn_id="turn",
            profile=profile, usage=usage(0, 40000), started_at=clock[0], provider="fixture", **extra)

    try:
        assert capture(native) == capture(portable) is True
        assert native.snapshot("binding") == portable.snapshot("binding")
        a, b = native.begin("epoch", "binding"), portable.begin("epoch", "binding")
        assert a is not None and b is not None
        assert native.begin("epoch", "binding") is None
        assert native.snapshot("binding") == portable.snapshot("binding")
        started = clock[0] + 5
        clock[0] = started + 1
        facts = usage(40000)
        provider = "fixture"
        rejection = ""
        if case == "missing":
            facts = replace(facts, reported_fields=tuple(x for x in facts.reported_fields if x != "cache_write_input_tokens"))
        elif case == "provider":
            provider = "other"
        elif case == "write":
            facts = usage(39000, 1000)
        elif case == "removed":
            rejection = "reasoning_removed"
        elif case == "detached":
            assert capture(native, "new") == capture(portable, "new")
            assert not native.current_heartbeat(a)
        elif case == "expired":
            clock[0] = started + profile.ttl_seconds + 1
        def settle(book, anchor):
            return book.settle(anchor, facts, started_at=started, accepted=True, provider=provider, rejection_reason=rejection)
        expected = settle(portable, b)
        # The native path must not re-enter the portable cost or admission code.
        def forbidden(*_, **__):
            pytest.fail("portable cache billing or admission entered native account")
        with monkeypatch.context() as guard:
            guard.setattr(cache_keepalive, "action_budget", forbidden)
            guard.setattr(cache_keepalive, "complete_usage", forbidden)
            assert settle(native, a) == expected
            if case == "detached":
                with pytest.raises(RuntimeError, match="refused"):
                    settle(native, a)
        assert a.last_cost == b.last_cost
        assert native.snapshot("binding") == portable.snapshot("binding")
        if case == "renew":
            for _ in range(25):
                left, right = native.snapshot("binding"), portable.snapshot("binding")
                assert left == right
                if left["decision"] == "compact":
                    assert native.claim_compact("epoch", "binding") == portable.claim_compact("epoch", "binding") is True
                    assert native.compact_valid("epoch", "binding")
                    assert native.consume_anthropic_compact("epoch", "binding", carrier.token)
                    assert not native.consume_anthropic_compact("epoch", "binding", carrier.token)
                    break
                assert left["decision"] == "keepalive"
                clock[0] += 5
                a, b = native.begin("epoch", "binding"), portable.begin("epoch", "binding")
                assert a is not None and b is not None
                started = clock[0]
                clock[0] += 1
                assert settle(native, a) == settle(portable, b) is True
            else:
                pytest.fail("native paid budget did not terminate")
    finally:
        host.close()
