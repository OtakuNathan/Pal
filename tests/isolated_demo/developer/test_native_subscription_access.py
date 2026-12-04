"""Synthetic model-owned OAuth decisions against the portable subscription oracle."""
import json
import os
from pathlib import Path
import subprocess

import httpx
import pytest

from pal.llm.chatgpt import API_URL, ISSUER, PROFILE, QUOTA_CODE, ChatGPTAuthService, ChatGPTError
from pal.llm.secret_store import InMemorySecretStore, SecretRef


REF = SecretRef("pal.chatgpt", "client")
NOW = 1_700_000_000.0
SCOPES = ["openid", "chatgpt.tokens.use.direct"]


@pytest.fixture
def native_subscription_access_driver():
    configured = os.environ.get("PAL_NATIVE_SUBSCRIPTION_ACCESS_DRIVER")
    if not configured:
        root = os.environ.get("PAL_NATIVE_MODEL_BUILD")
        if root:
            configured = str(Path(root) / "native_subscription_access_driver")
    if not configured or not Path(configured).is_file():
        pytest.skip("native subscription access driver not built")
    return configured


def native(driver, op, **fields):
    result = subprocess.run([driver], input=json.dumps({"op": op, "now": NOW, **fields}).encode(),
                            capture_output=True, check=True, timeout=8)
    return json.loads(result.stdout)


def record(**updates):
    return {"auth_provider": PROFILE, "issuer": ISSUER, "subject": "synthetic-subject", "client_id": "client",
            "access_token": "fictional-access", "refresh_token": "fictional-refresh", "id_token": "fictional-id",
            "scopes": SCOPES.copy(), "expires_at": NOW + 3600, "earliest_refresh_at": 0,
            "usage_paused": False, "opaque": {"retained": True}, **updates}


def portable(original, *, tokens=None, error=None, allow_paused=False):
    store = InMemorySecretStore()
    store.set_secret(REF, json.dumps(original))
    calls = []

    def reply(req):
        calls.append(req)
        if error:
            return httpx.Response(400, json={"error": error})
        return httpx.Response(200, json=tokens or {"access_token": "new-access", "refresh_token": "new-refresh"})

    with httpx.Client(transport=httpx.MockTransport(reply)) as client:
        access = ChatGPTAuthService(store, client=client, clock=lambda: NOW)
        try:
            result = {"token": access.access_token(REF, allow_paused=allow_paused)}
        except ChatGPTError as failure:
            result = {"error": failure.code}
    return result, json.loads(store.get_secret(REF)), calls


@pytest.mark.parametrize(("updates", "allow"), [
    ({}, False), ({"expires_at": NOW + 121}, False), ({"expires_at": NOW + 120}, False),
    ({"expires_at": NOW - 1}, False), ({"expires_at": NOW + 20, "earliest_refresh_at": NOW + 90}, False),
    ({"expires_at": NOW - 1, "earliest_refresh_at": NOW + 90}, False),
    ({"usage_paused": True}, False), ({"usage_paused": True}, True), ({"scopes": ["openid"]}, False),
    ({"issuer": "https://invalid.example"}, False), ({"auth_provider": "other"}, False),
    ({"subject": ""}, False), ({"refresh_token": ""}, False), ({"needs_reauthorization": True}, False),
])
def test_native_subscription_access_admission_parity(native_subscription_access_driver, updates, allow):
    value = record(**updates)
    actual = native(native_subscription_access_driver, "assess", record=value, allow_paused=allow)
    expected, _, calls = portable(value, allow_paused=allow)
    assert actual == ({"refresh": True} if calls else expected)
    if calls:
        assert str(calls[0].url) == ISSUER + "/api/accounts/oauth/token"


@pytest.mark.parametrize("updates", [
    {}, {"expires_in": 60}, {"expires_in": -1}, {"earliest_refresh_at": NOW + 500},
    {"earliest_refresh_at": str(NOW + 500)}, {"earliest_refresh_at": "2023-11-14T22:14:20.250Z"},
    {"earliest_refresh_at": "2023-11-15T06:14:20.250+08:00"},
    {"earliest_refresh_at": "2023-11-14T17:14:20.250-05:00"},
    {"scope": "openid"}, {"scope": "openid chatgpt.tokens.use.direct"}, {"id_token": "next-id"},
])
def test_native_subscription_rotating_tokens_exact_record(native_subscription_access_driver, updates):
    value = record(expires_at=NOW - 1)
    tokens = {"access_token": "refreshed-fixture", "refresh_token": "rotated-fixture", **updates}
    actual = native(native_subscription_access_driver, "tokens", record=value, tokens=tokens)
    outcome, persisted, calls = portable(value, tokens=tokens)
    assert len(calls) == 1
    assert actual == {"record": persisted, "decision": outcome}


def test_native_subscription_refresh_form_parity(native_subscription_access_driver):
    from urllib.parse import urlencode
    value = record(expires_at=NOW - 1, refresh_token="fictional +%一&=")
    actual = native(native_subscription_access_driver, "form", record=value)
    assert actual == {"form": urlencode({"grant_type": "refresh_token", "client_id": "client",
                                          "refresh_token": value["refresh_token"], "resource": API_URL})}
    _, _, calls = portable(value)
    assert calls[0].content.decode() == actual["form"]


@pytest.mark.parametrize("code", ["invalid_grant", "invalid_refresh_token", "token_expired", "refresh_token_expired",
                                  "refresh_token_invalidated", "refresh_token_reused", "network_error", "server_error"])
def test_native_subscription_terminal_refresh_parity(native_subscription_access_driver, code):
    value = record(expires_at=NOW - 1)
    outcome, persisted, _ = portable(value, error=code)
    terminal = native(native_subscription_access_driver, "terminal", code=code)
    assert terminal == (outcome == {"error": "reauthorization_required"})
    assert (native(native_subscription_access_driver, "clear", record=value) if terminal else value) == persisted


def test_native_subscription_paused_and_resume_record(native_subscription_access_driver):
    value = record()
    store = InMemorySecretStore()
    store.set_secret(REF, json.dumps(value))
    access = ChatGPTAuthService(store)
    access.pause(REF)
    paused = native(native_subscription_access_driver, "pause", record=value)
    assert paused == json.loads(store.get_secret(REF))
    assert native(native_subscription_access_driver, "assess", record=paused) == {"error": QUOTA_CODE}
    access.resume(REF)
    assert native(native_subscription_access_driver, "pause", record=paused, paused=False) == json.loads(store.get_secret(REF))


def test_native_subscription_untrusted_profile_and_invalid_refresh_fail_closed(native_subscription_access_driver):
    driver = native_subscription_access_driver
    assert native(driver, "assess", record=record(client_id="other")) == {"error": "reauthorization_required"}
    for tokens in ({}, {"access_token": "a"}, {"access_token": "a", "refresh_token": "r", "expires_in": "bad"},
                   {"access_token": "a", "refresh_token": "r", "earliest_refresh_at": "ambiguous"}):
        assert native(driver, "tokens", record=record(), tokens=tokens) == {"error": "invalid_token_response"}
