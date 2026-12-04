"""FF/Portal model access runtime, real encrypted fixture records, fake HTTPS."""
import getpass
import json
import os
from pathlib import Path
import socket
import subprocess
import time
from urllib.parse import parse_qs

import pytest

from pal.llm.chatgpt import API_URL, ISSUER, PROFILE, QUOTA_CODE
from pal.llm.secret_store import EncryptedFileSecretStore, SecretRef


REF = SecretRef("pal.chatgpt", "client")
SCOPES = ["openid", "chatgpt.tokens.use.direct"]


@pytest.fixture
def native_subscription_access_runtime_driver():
    configured = os.environ.get("PAL_NATIVE_SUBSCRIPTION_ACCESS_RUNTIME_DRIVER")
    if not configured:
        root = os.environ.get("PAL_NATIVE_MODEL_BUILD")
        if root:
            configured = str(Path(root) / "native_subscription_access_runtime_driver")
    if not configured or not Path(configured).is_file():
        pytest.skip("native subscription access runtime driver not built")
    return configured


def record(**updates):
    return {"auth_provider": PROFILE, "issuer": ISSUER, "subject": "fictional-sub",
            "client_id": "client", "access_token": "fixture-access", "refresh_token": "fixture-refresh",
            "id_token": "fixture-id", "scopes": SCOPES, "expires_at": time.time() + 3600,
            "earliest_refresh_at": 0, "usage_paused": False, "opaque": {"retained": True}, **updates}


def run(driver, root, **config):
    payload = {"username": getpass.getuser(), "hostname": socket.gethostname(), **config}
    reply = subprocess.run([driver, str(root)], input=json.dumps(payload).encode(),
                           capture_output=True, check=True, timeout=12)
    return json.loads(reply.stdout)


def store_record(root, value=None):
    store = EncryptedFileSecretStore(root / "secrets.json")
    if value is not None:
        store.set_secret(REF, json.dumps(value))
    return store


def saved(store):
    return json.loads(store.get_secret(REF))


def test_native_access_runtime_fresh_credential_no_network(native_subscription_access_runtime_driver, tmp_path):
    value = record()
    store = store_record(tmp_path, value)
    result = run(native_subscription_access_runtime_driver, tmp_path)
    assert result["requests"] == []
    assert result["outcomes"][0]["token"] == "Bearer fixture-access"
    assert len(result["outcomes"][0]["binding"]) == 64
    assert saved(store) == value


def test_native_access_runtime_concurrent_rotation_joins_and_commits_once(native_subscription_access_runtime_driver, tmp_path):
    value = record(expires_at=time.time() - 1)
    store = store_record(tmp_path, value)
    result = run(native_subscription_access_runtime_driver, tmp_path, mode="concurrent",
                 response={"access_token": "rotated-access", "refresh_token": "rotated-refresh",
                           "expires_in": 3600, "earliest_refresh_at": time.time() + 120})
    assert len(result["requests"]) == 1
    request = result["requests"][0]
    assert request["url"] == ISSUER + "/api/accounts/oauth/token" and request["method"] == "POST"
    assert parse_qs(request["body"]) == {"grant_type": ["refresh_token"], "client_id": ["client"],
                                        "refresh_token": ["fixture-refresh"], "resource": [API_URL]}
    assert len(result["outcomes"]) == 2 and result["outcomes"][0] == result["outcomes"][1]
    assert result["outcomes"][0]["token"] == "Bearer rotated-access"
    persisted = saved(store)
    assert persisted["access_token"] == "rotated-access" and persisted["refresh_token"] == "rotated-refresh"
    assert persisted["id_token"] == value["id_token"] and persisted["opaque"] == value["opaque"]
    assert persisted["expires_at"] > time.time() + 3500


@pytest.mark.parametrize(("code", "expected", "cleared"), [
    ("invalid_grant", "reauthorization_required", True),
    ("refresh_token_reused", "reauthorization_required", True),
    ("reauthorization_required", "reauthorization_required", False),
    ("server_error", "server_error", False),
])
def test_native_access_runtime_terminal_refresh_exact_persistence(native_subscription_access_runtime_driver, tmp_path, code, expected, cleared):
    value = record(expires_at=time.time() - 1)
    store = store_record(tmp_path, value)
    result = run(native_subscription_access_runtime_driver, tmp_path, status=400,
                 response={"error": {"code": code, "param": "refresh_token", "message": "fictional diagnostic"}})
    assert len(result["requests"]) == 1
    assert result["outcomes"] == [{"error": expected, "status": 400, "request_id": "req_fixture",
                                   "param": "refresh_token", "retryable": False, "extent": 0}]
    persisted = saved(store)
    if cleared:
        assert persisted["needs_reauthorization"] is True
        assert not {"access_token", "refresh_token", "id_token"} & persisted.keys()
    else:
        assert persisted == value


def test_native_access_runtime_network_unknown_is_not_generation_submission(native_subscription_access_runtime_driver, tmp_path):
    value = record(expires_at=time.time() - 1)
    store = store_record(tmp_path, value)
    result = run(native_subscription_access_runtime_driver, tmp_path, network=True)
    assert len(result["requests"]) == 1
    error = result["outcomes"][0]
    assert error["error"] == "network_error" and error["retryable"] and error["extent"] == 0
    assert saved(store) == value


@pytest.mark.parametrize("response", [{"access_token": "invalid"}, {"access_token": "a", "refresh_token": "r", "expires_in": "bad"}])
def test_native_access_runtime_invalid_refresh_never_writes(native_subscription_access_runtime_driver, tmp_path, response):
    value = record(expires_at=time.time() - 1)
    store = store_record(tmp_path, value)
    result = run(native_subscription_access_runtime_driver, tmp_path, response=response)
    error = result["outcomes"][0]
    assert error["error"] == "invalid_token_response" and error["status"] == 200 and error["request_id"] == "req_fixture"
    assert saved(store) == value


def test_native_access_runtime_scope_revocation_still_commits_rotation(native_subscription_access_runtime_driver, tmp_path):
    value = record(expires_at=time.time() - 1)
    store = store_record(tmp_path, value)
    result = run(native_subscription_access_runtime_driver, tmp_path,
                 response={"access_token": "a-new", "refresh_token": "r-new", "scope": "openid"})
    assert result["outcomes"][0]["error"] == "plan_permission_missing"
    assert saved(store)["refresh_token"] == "r-new" and saved(store)["scopes"] == ["openid"]


def test_native_access_runtime_pause_resume_and_missing_profile(native_subscription_access_runtime_driver, tmp_path):
    driver = native_subscription_access_runtime_driver
    store = store_record(tmp_path)
    assert run(driver, tmp_path)["outcomes"][0]["error"] == "reauthorization_required"
    assert run(driver, tmp_path, mode="resume")["outcomes"] == [{"changed": False}]
    value = record()
    store.set_secret(REF, json.dumps(value))
    assert run(driver, tmp_path, mode="pause")["outcomes"] == [{"changed": True}]
    assert saved(store)["usage_paused"] is True
    paused = run(driver, tmp_path)
    assert paused["outcomes"][0]["error"] == QUOTA_CODE and paused["requests"] == []
    assert run(driver, tmp_path, mode="resume")["outcomes"] == [{"changed": True}]
    assert saved(store)["usage_paused"] is False
    assert run(driver, tmp_path)["outcomes"][0]["token"] == "Bearer fixture-access"
