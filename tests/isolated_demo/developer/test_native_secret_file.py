"""Private synthetic native/Python secret file parity, including lock ownership."""
import fcntl
import json
import os
from pathlib import Path
import stat
import subprocess

import pytest
from cryptography.fernet import Fernet
from pal.llm.secret_store import EncryptedFileSecretStore, SecretRef, _derive_fernet_key


@pytest.fixture
def native_secret_file_driver():
    configured = os.environ.get("PAL_NATIVE_SECRET_FILE_DRIVER")
    if not configured:
        root = os.environ.get("PAL_NATIVE_MODEL_BUILD")
        if root:
            configured = str(Path(root) / "native_secret_file_driver")
    if not configured or not Path(configured).is_file():
        pytest.skip("native secret file driver not built")
    return configured


def keys(root):
    return (_derive_fernet_key(runtime_root=str(root)),
            _derive_fernet_key(runtime_root=str(root), include_hostname=True))


def command(root, mode, service="fixture", account="example", payload=b"", custom=None):
    key, legacy = custom or keys(root)
    return b"\n".join((mode.encode(), key, legacy, service.encode(), account.encode(), payload))


def run(driver, root, mode, **kwargs):
    result = subprocess.run([driver, str(root)], input=command(root, mode, **kwargs),
                            capture_output=True, check=True, timeout=10)
    status, _, output = result.stdout.partition(b"\n")
    return status, output


def test_native_secret_transactions_match_portable_file(native_secret_file_driver, tmp_path):
    driver = native_secret_file_driver
    path = tmp_path / "secrets.json"
    assert run(driver, tmp_path, "get") == (b"error:1", b"")
    assert run(driver, tmp_path, "set", payload="虚构的密钥".encode()) == (b"ok", b"")
    portable = EncryptedFileSecretStore(path)
    assert portable.get_secret(SecretRef("fixture", "example")) == "虚构的密钥"
    portable.set_secret(SecretRef("unrelated", "api-key"), "unrelated synthetic")
    before = json.loads(path.read_text())["unrelated:api-key"]["encrypted"]
    assert run(driver, tmp_path, "set", payload=b"rotated fixture") == (b"ok", b"")
    assert portable.get_secret(SecretRef("fixture", "example")) == "rotated fixture"
    assert portable.get_secret(SecretRef("unrelated")) == "unrelated synthetic"
    assert json.loads(path.read_text())["unrelated:api-key"]["encrypted"] == before
    assert run(driver, tmp_path, "get") == (b"ok", b"rotated fixture")
    assert stat.S_IMODE(path.stat().st_mode) == 0o600
    assert stat.S_IMODE((tmp_path / "secrets.json.lock").stat().st_mode) == 0o600
    assert not list(tmp_path.glob(".secrets-*"))


def test_native_secret_legacy_migration_matches_python(native_secret_file_driver, tmp_path):
    primary, legacy = keys(tmp_path)
    path = tmp_path / "secrets.json"
    path.write_text(json.dumps({
        "fixture:example": {"service": "fixture", "account": "example",
                            "encrypted": Fernet(legacy).encrypt(b"legacy fixture").decode()},
        "plaintext": {"service": "other", "value": "plaintext synthetic"},
    }))
    assert run(native_secret_file_driver, tmp_path, "get") == (b"ok", b"legacy fixture")
    migrated = json.loads(path.read_text())
    assert Fernet(primary).decrypt(migrated["fixture:example"]["encrypted"].encode()) == b"legacy fixture"
    assert Fernet(primary).decrypt(migrated["other:api-key"]["encrypted"].encode()) == b"plaintext synthetic"
    assert "value" not in path.read_text()
    assert EncryptedFileSecretStore(path).get_secret(SecretRef("other")) == "plaintext synthetic"


@pytest.mark.parametrize("corruption", ["json", "unrelated", "duplicate", "wrong-key"])
def test_native_secret_refuses_overwrite_of_unreadable_store(native_secret_file_driver, tmp_path, corruption):
    primary, _ = keys(tmp_path)
    path = tmp_path / "secrets.json"
    valid = {"service": "fixture", "account": "example", "encrypted": Fernet(primary).encrypt(b"valid").decode()}
    if corruption == "json":
        previous = b'{"invalid":'
    elif corruption == "unrelated":
        previous = json.dumps({"valid": valid, "bad": {"service": "bad", "encrypted": "not-a-token"}}).encode()
    elif corruption == "duplicate":
        previous = json.dumps({"valid": valid, "duplicate": valid}).encode()
    else:
        previous = json.dumps({"valid": {**valid, "encrypted": Fernet(Fernet.generate_key()).encrypt(b"fixture").decode()}}).encode()
    path.write_bytes(previous)
    assert run(native_secret_file_driver, tmp_path, "get") == (b"error:2", b"")
    assert run(native_secret_file_driver, tmp_path, "set", payload=b"new") == (b"error:2", b"")
    assert path.read_bytes() == previous
    assert not list(tmp_path.glob(".secrets-*"))


def test_native_secret_and_python_share_exclusive_fence(native_secret_file_driver, tmp_path):
    driver = native_secret_file_driver
    store = EncryptedFileSecretStore(tmp_path / "secrets.json")
    store.set_secret(SecretRef("fixture", "example"), "synthetic")
    with store.transaction():
        assert run(driver, tmp_path, "get") == (b"error:4", b"")
    proc = subprocess.Popen([driver, str(tmp_path)], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    try:
        proc.stdin.write(command(tmp_path, "hold"))
        proc.stdin.flush()
        assert proc.stdout.readline() == b"ready\n"
        with open(tmp_path / "secrets.json.lock", "r+b") as lock:
            with pytest.raises(BlockingIOError):
                fcntl.flock(lock.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
        proc.stdin.write(b"x")
        proc.stdin.flush()
        assert proc.stdout.readline() == b"ok\n"
        assert proc.wait(timeout=4) == 0
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=4)
        proc.stdin.close()
        proc.stdout.close()
    assert run(driver, tmp_path, "get") == (b"ok", b"synthetic")


def test_native_secret_rejects_invalid_update_and_symlink(native_secret_file_driver, tmp_path):
    driver = native_secret_file_driver
    path = tmp_path / "secrets.json"
    assert run(driver, tmp_path, "set", payload=b"value") == (b"ok", b"")
    before = path.read_bytes()
    assert run(driver, tmp_path, "set", payload=b"invalid\xff") == (b"error:0", b"")
    assert path.read_bytes() == before
    other = tmp_path / "untouched"
    path.rename(other)
    path.symlink_to(other)
    status, output = run(driver, tmp_path, "set", payload=b"new")
    assert status.startswith(b"error:") and not output
    assert other.read_bytes() == before and path.is_symlink()


def test_native_secret_store_derived_key_matches_existing_deployment_identity(native_secret_file_driver, tmp_path):
    import getpass
    import socket
    primary, legacy = keys(tmp_path)
    path = tmp_path / "secrets.json"
    path.write_text(json.dumps({
        "fixture:example": {"service": "fixture", "account": "example",
                            "encrypted": Fernet(legacy).encrypt(b"legacy identity fixture").decode()},
    }))
    identity = (getpass.getuser().encode(), socket.gethostname().encode())
    assert run(native_secret_file_driver, tmp_path, "derive_get", custom=identity) == (b"ok", b"legacy identity fixture")
    stored = json.loads(path.read_text())["fixture:example"]["encrypted"]
    assert Fernet(primary).decrypt(stored.encode()) == b"legacy identity fixture"
