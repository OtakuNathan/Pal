"""Cross-language envelope compatibility; only freshly generated fixture keys."""
import base64
import os
from pathlib import Path
import subprocess

import pytest
from cryptography.fernet import Fernet


@pytest.fixture
def native_fernet_driver():
    configured = os.environ.get("PAL_NATIVE_FERNET_DRIVER")
    if not configured:
        root = os.environ.get("PAL_NATIVE_MODEL_BUILD")
        if root:
            configured = str(Path(root) / "native_fernet_envelope_driver")
    if not configured or not Path(configured).is_file():
        pytest.skip("native Fernet envelope driver not built")
    return configured


def run(driver, mode, key, data):
    result = subprocess.run([driver, "fixture"], input=mode.encode() + b"\n" + key + b"\n" + data,
                            capture_output=True, check=True, timeout=10)
    status, _, output = result.stdout.partition(b"\n")
    return status, output


@pytest.mark.parametrize("payload", [
    b"", b"x", b"z" * 15, b"z" * 16, b"z" * 17, bytes(range(256)),
    "测试 🌱\nfictional secret".encode(), b"x" * 131072,
], ids=["empty", "one", "15", "16", "17", "byte-values", "unicode", "large"])
def test_fernet_native_python_interoperability(native_fernet_driver, payload):
    key = Fernet.generate_key()
    portable = Fernet(key)
    status, actual = run(native_fernet_driver, "open", key, portable.encrypt(payload))
    assert status == b"ok" and actual == payload
    status, token = run(native_fernet_driver, "seal", key, payload)
    assert status == b"ok" and portable.decrypt(token) == payload
    assert portable.extract_timestamp(token) == 1234567890
    second_status, second_token = run(native_fernet_driver, "seal", key, payload)
    assert second_status == b"ok" and second_token != token


@pytest.mark.parametrize("index", [0, 3, 9, 25, -1])
def test_fernet_native_rejects_mutated_authenticated_token(native_fernet_driver, index):
    key = Fernet.generate_key()
    raw = bytearray(base64.urlsafe_b64decode(Fernet(key).encrypt(b"fictional secret")))
    raw[index] ^= 1
    status, output = run(native_fernet_driver, "open", key, base64.urlsafe_b64encode(raw))
    assert status.startswith(b"error:") and output == b""


def test_fernet_native_rejects_wrong_key_and_malformed_values(native_fernet_driver):
    key = Fernet.generate_key()
    valid = Fernet(key).encrypt(b"fictional secret")
    other = Fernet.generate_key()
    assert run(native_fernet_driver, "open", other, valid) == (b"error:1", b"")
    for data in (b"", b"invalid", b"AAAA====", b"$$$$", valid[:-4]):
        status, output = run(native_fernet_driver, "open", key, data)
        assert status.startswith(b"error:") and output == b""
    for bad_key in (b"", b"no-key", base64.urlsafe_b64encode(b"short")):
        status, output = run(native_fernet_driver, "seal", bad_key, b"fixture")
        assert status.startswith(b"error:") and output == b""


def test_native_secret_envelope_keeps_default_size_policy(native_fernet_driver):
    key = Fernet.generate_key()
    payload = b"x" * (16 * 1024 * 1024 + 1)
    assert run(native_fernet_driver, "seal", key, payload) == (b"error:2", b"")
    assert run(native_fernet_driver, "open", key, Fernet(key).encrypt(payload)) == (b"error:2", b"")
