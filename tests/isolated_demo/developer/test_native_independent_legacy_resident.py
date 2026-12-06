"""Actual CLI/socket turns with separate legacy and native checkout processes.

No real provider, tool invocation, user runtime or credentials are involved.
The native command currently selects the candidate native resident entrypoint;
this test does not assert that the remaining Python owners have been retired.
"""
from __future__ import annotations

import json
import os
from pathlib import Path
import subprocess
import socket
import sys
import tempfile
import time

import pytest

from tests.isolated_demo.developer.test_native_independent_legacy_wire import legacy_root  # noqa: F401
from tests.test_native_operator_dogfood import OperatorProvider


def run_host(args, env, root, messages, *, native, tag):
    with (root.parent / f"host-{tag}.log").open("w+") as service_log:
        service = subprocess.Popen([*args, "run", *(["--native-core"] if native else [])],
                                   env=env, cwd=root.parent, stdout=service_log, stderr=service_log)
        completed = False

        def failure():
            service_log.flush()
            return (root.parent / f"host-{tag}.log").read_text()[-6000:]

        try:
            deadline = time.monotonic() + 30
            while True:
                assert service.poll() is None, failure()
                assert time.monotonic() < deadline, failure()
                if (root / "pal.sock").is_socket():
                    try:
                        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as probe:
                            probe.settimeout(0.2)
                            probe.connect(str(root / "pal.sock"))
                        break
                    except OSError:
                        pass
                time.sleep(0.02)
            output = []
            for text in messages:
                client = subprocess.run([*args, "client", "--message", text], env=env, cwd=root.parent,
                                        capture_output=True, text=True, timeout=45)
                assert client.returncode == 0, (client.stdout, client.stderr, failure())
                assert "[llm-error]" not in client.stderr and "[error]" not in client.stderr, (client.stderr, failure())
                output.append(client.stdout)
            completed = True
            return output
        finally:
            if service.poll() is None:
                service.terminate()
                try:
                    service.wait(timeout=20)
                except subprocess.TimeoutExpired:
                    service.kill()
                    service.wait(timeout=5)
            if completed:
                assert service.returncode == 0, failure()


def run_checkout(source, artifact, fixture, root, *, native):
    runner = Path(__file__).with_name("private_resident_entry.py").resolve()
    home = root.parent / "home"
    home.mkdir()
    # Do not pass the user's actual provider credentials, proxies or runtime
    # configuration into either private resident.
    env = {key: os.environ[key] for key in ("PATH", "LANG", "LC_ALL", "LC_CTYPE", "TZ") if key in os.environ}
    env.update(PAL_HOME=str(root), HOME=str(home), XDG_CONFIG_HOME=str(home / "config"),
               XDG_CACHE_HOME=str(home / "cache"), XDG_DATA_HOME=str(home / "data"),
               PAL_ORACLE_FIXTURE_KEY="synthetic-local-oracle-key")
    args = [sys.executable, "-I", str(runner), str(source), str(artifact) if artifact else "-", str(root)]
    prepared = subprocess.run([*args, "prepare", fixture.url], env=env, cwd=root.parent,
                              capture_output=True, text=True, timeout=30)
    assert prepared.returncode == 0, prepared.stderr
    output = run_host(args, env, root, (
        "Please acknowledge ORACLE_FIRST.", "/think high", "Please continue ORACLE_SECOND.",
    ), native=native, tag="initial")
    assert "fixture reply" in output[0] and "fixture reply" in output[2], output
    assert "high" in output[1].lower(), output[1]
    requests = [body for path, body in fixture.requests if path.endswith("/responses")]
    assert len(requests) == 2
    last = json.dumps(requests[-1], ensure_ascii=False)
    assert "ORACLE_FIRST" in last and "ORACLE_SECOND" in last and "fixture reply" in last

    # Real process restart without provisioning or changing the model again.
    restored = run_host(args, env, root, ("Please recall ORACLE_THIRD.",), native=native, tag="restored")
    assert "fixture reply" in restored[0], restored
    requests = [body for path, body in fixture.requests if path.endswith("/responses")]
    assert len(requests) == 3
    last = json.dumps(requests[-1], ensure_ascii=False)
    assert all(marker in last for marker in ("ORACLE_FIRST", "ORACLE_SECOND", "ORACLE_THIRD", "fixture reply"))
    assert fixture.heartbeats > 0, "fixture did not exercise streamed response"
    return (len(requests), requests[-1].get("model"), requests[-1].get("reasoning"))

def test_independent_legacy_and_native_cli_turns(legacy_root):
    if not (build := os.environ.get("PAL_NATIVE_MODEL_BUILD")):
        pytest.skip("actual native model build not supplied")
    source = Path(os.environ.get("PAL_NATIVE_ORACLE_SOURCE", Path(__file__).resolve().parents[3])).resolve()
    artifact = Path(build).resolve()
    cache = (artifact / "CMakeCache.txt").read_text()
    declared = next(line.split("=", 1)[1] for line in cache.splitlines()
                    if line.startswith("CMAKE_HOME_DIRECTORY:INTERNAL="))
    assert Path(declared).resolve() == source / "experiments/native_core"
    assert not subprocess.check_output(
        ["git", "-C", str(source), "status", "--porcelain", "--untracked-files=no"], text=True
    ).strip(), "native oracle source has tracked edits"
    results = []
    # Keep Unix socket paths short even when the source checkout is deeply nested.
    for checkout, image, native in ((legacy_root, None, False), (source, artifact, True)):
        fixture = OperatorProvider()
        try:
            with tempfile.TemporaryDirectory(prefix="pal-oracle-") as tmp:
                results.append(run_checkout(checkout, image, fixture, Path(tmp) / "r", native=native))
        finally:
            fixture.close()
    assert results[0] == results[1]
    assert results[0][1] == "gpt-6.2-sol"
