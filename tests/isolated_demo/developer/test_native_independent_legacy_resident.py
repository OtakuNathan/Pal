"""Actual CLI/socket turns with separate legacy and native checkout processes.

Tool queries and authorized fixture mutations run in disposable runtimes.
No real provider, user runtime or credentials are involved.
The release case runs the installed public CLI on a legacy-provisioned
root. The separate mixed fixture exercises only the transitional graph.
"""
from __future__ import annotations

import asyncio
from copy import deepcopy
import json
import re
import os
from pathlib import Path
import subprocess
import socket
import sqlite3
import sys
import tempfile
import threading
import time
from textwrap import dedent
from uuid import uuid4

import pytest

from tests.isolated_demo.developer.test_native_independent_legacy_wire import legacy_root  # noqa: F401
from tests.test_native_plugin_management import plugin_inspector  # noqa: F401
from tests.test_native_operator_dogfood import OperatorProvider


async def run_matrix_session(root, actions, *, native, installed=False, observe=None, expected_usage=(120, 15)):
    from pal.channel.endpoints.socket_protocol import pack_socket_message, read_socket_message

    reader, writer = await asyncio.open_unix_connection(str(root / "pal.sock"))
    reused = 0
    completed_ids = set()

    async def send(payload):
        writer.write(pack_socket_message(payload))
        await writer.drain()

    async def command(text, *, panel_id=None, selection=False):
        nonlocal reused
        request = str(uuid4())
        await send({"type": "slash_command" if text.startswith("/") else "user_message",
                    "request_id": request, "text": text})
        frames = []
        async with asyncio.timeout(45):
            while True:
                frame = await read_socket_message(reader)
                if delivery := frame.get("_pal_delivery_id"):
                    await send({"type": "delivery_ack", "delivery_id": delivery})
                identity = frame.get("request_id")
                # Legacy retains the pending panel's original reply handle.
                # Observe this defect only on the exact preceding panel.
                if identity != request:
                    if not native and panel_id is not None and identity == panel_id:
                        reused += 1
                    elif identity in completed_ids and frame.get("type") in {"done", "llm_done"}:
                        # A previously acknowledged terminal may be delivered
                        # again; it is never the new command's receipt.
                        continue
                    else:
                        raise AssertionError(frame)
                frames.append(frame)
                assert frame.get("type") not in {"error", "llm_error"}, frames
                if frame.get("type") == "done" or (
                    frame.get("type") == "llm_done" and frame.get("finish_reason") not in {None, "tool_calls"}
                ):
                    if selection:
                        body = "".join(str(item.get("text") or "") for item in frames)
                        assert "Model switch failed:" not in body, frames
                        if "Model updated to " not in body:
                            continue
                    completed_ids.add(request)
                    return request, frames

    async def idle(*, check_usage=False):
        async with asyncio.timeout(20):
            while True:
                _, frames = await command("/status")
                body = "".join(str(frame.get("text") or "") for frame in frames)
                if installed:
                    status = json.loads(body)
                    assert status["event"] == "status"
                    if status["activity"] == "idle" and status["active_turns"] == 0 and status["queued_messages"] == 0:
                        if check_usage:
                            total = status["usage"]["total"]
                            assert total["latest_usage_reported"] is True
                            assert (total["latest_input_tokens"], total["latest_output_tokens"]) == expected_usage
                        return
                elif "**State**: idle" in body and "**Active turns**: 0" in body and "**Queued messages**: 0" in body:
                    if check_usage:
                        assert f"**Input**: {expected_usage[0]} · **Output**: {expected_usage[1]}" in body, body
                    return
                await asyncio.sleep(0.05)

    try:
        await send({"type": "session_ready", "delivery_ack_v1": True})
        output = []
        for action in actions:
            if not isinstance(action, tuple):
                started = time.perf_counter_ns() if observe else 0
                _, frames = await command(action)
                elapsed = time.perf_counter_ns() - started if observe else 0
                output.append(json.dumps(frames))
                await idle(check_usage=not action.startswith("/"))
                if observe:
                    observe(writer, elapsed)
                continue
            assert action[0] == "switch"
            if installed:
                _, frames = await command(f"/model {action[1]} low")
                advice = json.loads(frames[0]["text"].splitlines()[0])
                assert advice["event"] == "advice" and (advice["confirmable"] or advice["compact_confirmable"]), advice
                assert (advice["target_endpoint"], advice["target_effort"]) == (action[1], "low")
                _, frames = await command("/confirm")
                selected = json.loads(frames[0]["text"].splitlines()[0])
                assert selected["event"] == "selected" and selected["endpoint"] == action[1] and selected["effort"] == "low", selected
                output.append(json.dumps(selected))
                await idle()
                continue
            panel_id, frames = await command(f"/model {action[1]}")
            panel = json.dumps(frames)
            token = re.search(r"model_[0-9a-f]{12}", panel)
            assert token, panel
            _, confirm = await command(f"/model confirm {token[0]}", panel_id=panel_id)
            assert "/model think" in json.dumps(confirm), confirm
            _, selected = await command(f"/model think {token[0]} low", panel_id=panel_id, selection=True)
            output.append(json.dumps({"frames": selected, "legacy_reused_reply_frames": reused}))
            await idle()
        return output
    finally:
        writer.close()
        await writer.wait_closed()


def run_host(args, env, root, messages, *, native, tag, expected_failure=None, session=None):
    installed = native and len(args) == 1
    def command(mode):
        return [*args, mode, "--runtime-root", str(root)] if installed else [*args, mode]
    with (root.parent / f"host-{tag}.log").open("w+") as service_log:
        service = subprocess.Popen([*command("run"), *(["--native-core"] if native and not installed else [])],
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
            if session is not None:
                output = asyncio.run(session(root))
            elif any(isinstance(action, tuple) for action in messages):
                try:
                    output = asyncio.run(run_matrix_session(root, messages, native=native, installed=installed))
                except Exception as exc:
                    raise AssertionError(f"{tag}, native={native}: {failure()}") from exc
            else:
                output = []
                for text in messages:
                    client = subprocess.run([*command("client"), "--message", text], env=env, cwd=root.parent,
                                            capture_output=True, text=True, timeout=45)
                    assert client.returncode == 0, (client.stdout, client.stderr, failure())
                    if text == expected_failure:
                        output.append((client.stdout, client.stderr))
                        continue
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


def prepare_checkout(source, artifact, fixture, root, *, matrix=False):
    runner = Path(__file__).with_name("private_resident_entry.py").resolve()
    home = root.parent / "home"
    home.mkdir()
    root.mkdir(mode=0o700)
    # Do not pass the user's actual provider credentials, proxies or runtime
    # configuration into either private resident.
    env = {key: os.environ[key] for key in ("PATH", "LANG", "LC_ALL", "LC_CTYPE", "TZ") if key in os.environ}
    env.update(PAL_HOME=str(root), HOME=str(home), XDG_CONFIG_HOME=str(home / "config"),
               XDG_CACHE_HOME=str(home / "cache"), XDG_DATA_HOME=str(home / "data"),
               PAL_ORACLE_FIXTURE_KEY="synthetic-local-oracle-key")
    installed = artifact is not None and artifact.name == "pal" and artifact.is_file()
    args = [sys.executable, "-I", str(runner), str(source), str(artifact) if artifact and not installed else "-", str(root)]
    prepared = subprocess.run([*args, "prepare", fixture.url, *(["matrix"] if matrix else []), *(["release"] if installed else [])], env=env, cwd=root.parent,
                              capture_output=True, text=True, timeout=30)
    assert prepared.returncode == 0, prepared.stderr
    return ([str(artifact)] if installed else args), env


def run_checkout(source, artifact, fixture, root, *, native):
    args, env = prepare_checkout(source, artifact, fixture, root)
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
    # This loopback route has no configuration-update capability. The
    # selected level changes immediately, the frozen request root does not.
    assert [body["max_output_tokens"] for body in requests] == [8192] * 3
    assert [body["reasoning"]["effort"] for body in requests] == ["low"] * 3
    assert not any(item.get("type") == "configuration_update" for body in requests for item in body["input"])
    if artifact and artifact.is_file():
        after = run_host(args, env, root, ("/compact", "Please continue ORACLE_FOURTH."), native=True, tag="compact")
        assert "fixture reply" in after[1], after
        fourth = [body for path, body in fixture.requests if path.endswith("/responses") and "ORACLE_FOURTH" in json.dumps(body)]
        assert len(fourth) == 1 and fourth[0]["reasoning"]["effort"] == "high", after
        assert fourth[0]["max_output_tokens"] == 8192
    return (len(requests), requests[-1].get("model"), requests[-1].get("reasoning"))

@pytest.fixture(params=["mixed", "release"])
def native_checkout(request, legacy_root):
    if request.param == "release":
        prefix = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
        if not prefix:
            pytest.skip("installed private native release prefix not supplied")
        cli = Path(prefix).resolve() / "bin/pal"
        assert cli.is_file() and cli.with_name("pal-native").is_file()
        return legacy_root, cli
    # The transitional subprocess imports _pal_native_resident. A direct
    # bootstrap build may contain the model DSOs but no Python extension.
    build = os.environ.get("PAL_NATIVE_LIVE_DIR") or os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build:
        pytest.skip("mixed native extension build not supplied")
    source = Path(os.environ.get("PAL_NATIVE_ORACLE_SOURCE", Path(__file__).resolve().parents[3])).resolve()
    artifact = Path(build).resolve()
    cache = (artifact / "CMakeCache.txt").read_text()
    declared = next(line.split("=", 1)[1] for line in cache.splitlines()
                    if line.startswith("CMAKE_HOME_DIRECTORY:INTERNAL="))
    assert Path(declared).resolve() == source / "src"
    if pin := os.environ.get("PAL_NATIVE_ORACLE_TREE_SHA256"):
        from scripts.native.oracle_digest import source_digest
        def check_source():
            assert source_digest(source) == pin, "mixed oracle source changed after pinning"
        check_source()
        request.addfinalizer(check_source)
    else:
        assert not subprocess.check_output(
            ["git", "-C", str(source), "status", "--porcelain", "--untracked-files=no"], text=True
        ).strip(), "native oracle source has tracked edits, pin local sources with scripts/native/oracle_digest.py"
    return source, artifact


def test_independent_legacy_and_native_cli_turns(legacy_root, native_checkout):
    source, artifact = native_checkout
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

def test_independent_legacy_and_native_cross_shape_switches(legacy_root, native_checkout):
    source, artifact = native_checkout
    targets = [
        ("anthropic-claude-opus-5.5", "/messages", "claude-opus-5.5"),
        ("zai-glm-5.4", "/chat/completions", "glm-5.4"),
        ("google-gemini-4-carbon", "/interactions", "gemini-4-carbon"),
    ]
    observed = []
    for checkout, image, native in ((legacy_root, None, False), (source, artifact, True)):
        fixture = OperatorProvider()
        try:
            with tempfile.TemporaryDirectory(prefix="pal-model-oracle-") as tmp:
                root = Path(tmp) / "r"
                args, env = prepare_checkout(checkout, image, fixture, root, matrix=True)
                actions = ["Please greet ORACLE_INITIAL."]
                for i, (target, _, _) in enumerate(targets):
                    actions += [("switch", target), f"Please answer ORACLE_SWITCH_{i}."]
                output = run_host(args, env, root, actions, native=native, tag="matrix")
                assert all("fixture reply" in output[i] for i in (0, 2, 4, 6)), output
                # Restart with the last selected endpoint, without provisioning
                # or another selection. The ordinary user payload is opaque
                # Unicode text, not a JSON object or a local control record.
                followup = 'ORACLE_RESTORE: 中文🌚 {"context_key": "literal"}'
                restored = run_host(args, env, root, (followup,), native=native, tag="matrix-restored")
                assert "fixture reply" in restored[0], restored
                route_trace = []
                for marker, path_suffix, model in [
                    ("ORACLE_INITIAL", "/responses", "gpt-6.2-sol"),
                    *((f"ORACLE_SWITCH_{i}", suffix, model) for i, (_, suffix, model) in enumerate(targets)),
                    ("ORACLE_RESTORE", targets[-1][1], targets[-1][2]),
                ]:
                    matching = [(index, body) for index, (path, body) in enumerate(fixture.requests)
                                if path.endswith(path_suffix) and body.get("model") == model
                                and marker in json.dumps(body, ensure_ascii=False)]
                    assert matching, (marker, model)
                    index, body = matching[0]
                    if path_suffix == "/responses":
                        assert body["max_output_tokens"] == 8192
                    elif path_suffix == "/messages":
                        assert body["max_tokens"] == 3072
                    elif path_suffix == "/chat/completions":
                        assert body["max_tokens"] == 6144
                    else:
                        # No explicit output limit. Legacy uses context_window
                        # before the runtime fallback, capped by OUTPUT_LIMIT.
                        assert body["generation_config"]["max_output_tokens"] == 65535
                    if marker == "ORACLE_RESTORE":
                        wire = json.dumps(body, ensure_ascii=False)
                        assert "ORACLE_SWITCH_2" in wire and "中文🌚" in wire, wire
                        assert "literal" in wire
                    route_trace.append((index, path_suffix, model))
                assert [entry[0] for entry in route_trace] == sorted({entry[0] for entry in route_trace})
                observed.append([(suffix, model) for _, suffix, model in route_trace])
        finally:
            fixture.close()

    assert observed[0] == observed[1]


def test_installed_replay_switch_roundtrip_and_semantic_handoff(legacy_root):
    """Identical replay origins can switch in both directions before a cross-shape handoff."""
    if not (prefix := os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")):
        pytest.skip("installed private native release prefix not supplied")
    cli = Path(prefix).resolve() / "bin/pal"
    fixture = OperatorProvider()
    try:
        with tempfile.TemporaryDirectory(prefix="pal-switch-replay-") as tmp:
            root = Path(tmp) / "r"
            args, env = prepare_checkout(legacy_root, cli, fixture, root, matrix=True)
            db = sqlite3.connect(root / "pal.sqlite3")
            try:
                db.row_factory = sqlite3.Row
                source = dict(db.execute("SELECT * FROM llm_endpoints WHERE endpoint_id=?",
                                         ("openai-gpt-6.2-sol",)).fetchone())
                # Keep the loopback URL, credential reference and replay contract.
                source.update(provider="mirror", endpoint_id="mirror-gpt-6.2-sol")
                db.execute("INSERT INTO llm_endpoints VALUES (" + ",".join("?" for _ in source) + ")",
                           tuple(source.values()))
                db.commit()
            finally:
                db.close()
            actions = ["SWITCH_FIRST", "SWITCH_WARM", ("switch", "mirror-gpt-6.2-sol"), "SWITCH_MIRROR",
                       ("switch", "openai-gpt-6.2-sol"), "SWITCH_RETURN",
                       ("switch", "anthropic-claude-opus-5.5"), "SWITCH_AFTER"]
            env["PAL_TRACE_CLOSED_INPUT"] = "1"
            replies = run_host(args, env, root, actions, native=True, tag="switch-replay")
            log = (root.parent / "host-switch-replay.log").read_text()
            assert re.findall(r"closed-input adopted=(\d+) shared=(\d)", log) == [("2", "1"), ("3", "1")]
            for i in (2, 4):
                assert "compact_checkpoint" not in json.loads(replies[i])
            assert json.loads(replies[6])["compact_checkpoint"] > 0
            run_host(args, env, root, ["SWITCH_RESTART"], native=True, tag="switch-restart")
            assert len(fixture.requests) == 7
            for i, (path, body) in enumerate(fixture.requests):
                raw = json.dumps(body)
                if i < 5:
                    assert path.endswith("/responses") and body["model"] == "gpt-6.2-sol"
                    assert "SWITCH_FIRST" in raw
                    if i >= 2:
                        assert "opaque-fixture-1" in raw and "SWITCH_MIRROR" in raw
                    if i >= 3:
                        assert "SWITCH_RETURN" in raw
                    assert ("The final visible JSON checkpoint" in raw) == (i == 4)
                else:
                    assert path.endswith("/messages") and body["model"] == "claude-opus-5.5"
                    assert "fixture continuity after model handoff" in raw and "SWITCH_AFTER" in raw
                    assert "opaque-fixture" not in raw and "SWITCH_FIRST" not in raw
                    assert ("SWITCH_RESTART" in raw) == (i == 6)
    finally:
        fixture.close()


def assert_process_usage(text, *, native, successes, failures=0):
    """Check the two public /status renderings against the same provider receipts."""
    attempts = successes + failures
    inputs, outputs = 120 * successes, 15 * successes
    if native:
        status = json.loads(text)
        assert status["event"] == "status"
        total = status["usage"]["total"]
        expected = {
            "request_count": attempts, "successful_request_count": successes,
            "failed_request_count": failures, "provider_request_count": attempts,
            "provider_response_count": successes, "failed_attempt_count": failures,
            "latest_input_tokens": 120, "latest_output_tokens": 15,
            "input_tokens": inputs, "output_tokens": outputs,
            "uncached_input_tokens": inputs, "cached_input_tokens": 0,
            "cache_write_input_tokens": 0, "usage_reported_request_count": successes,
        }
        assert {key: total[key] for key in expected} == expected
    else:
        assert "**Input**: 120 · **Output**: 15" in text
        assert f"**Logical requests**: {successes} successful, {failures} failed" in text
        assert f"**Provider attempts**: {attempts} total, {successes} completed, {failures} failed" in text
        assert f"**Input tokens**: {inputs} total; {inputs} uncached, 0 cache reads, 0 cache writes" in text
        assert f"**Output tokens**: {outputs} total" in text


def test_independent_installed_streamed_tool_restart(legacy_root):
    """Compare a real read-only tool, its continuation and its replay on both CLIs."""
    if not (prefix := os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")):
        pytest.skip("installed private native release prefix not supplied")
    cli = Path(prefix).resolve() / "bin/pal"
    assert cli.is_file() and cli.with_name("pal-native").is_file()
    observations = []
    for native in (False, True):
        fixture = OperatorProvider(first_tool="list_proactive_tasks")
        try:
            with tempfile.TemporaryDirectory(prefix="pal-tool-oracle-") as tmp:
                root = Path(tmp) / "r"
                args, env = prepare_checkout(legacy_root, cli if native else None, fixture, root)
                if native:
                    # Legacy provisioning has no native module declaration. Opt
                    # into this one installed provider on the private copy only.
                    (root / "config").mkdir(exist_ok=True)
                    from tests.isolated_demo.developer.portal_candidate import declare
                    declare(root, "proactive")
                first = run_host(args, env, root, ["ORACLE_INVENTORY", "/status"], native=native, tag="inventory")
                assert_process_usage(first[1], native=native, successes=2)
                assert "fixture reply 2" in first[0], first
                assert len(fixture.requests) == 2
                again = run_host(args, env, root, ["ORACLE_REPLAY", "/status"], native=native, tag="replay")
                assert_process_usage(again[1], native=native, successes=1)
                assert "fixture reply 3" in again[0], again
                assert len(fixture.requests) == 3 and fixture.heartbeats > 0
                observed = []
                for index, (path, body) in enumerate(fixture.requests):
                    assert path.endswith("/responses") and body["stream"]
                    assert body["model"] == "gpt-6.2-sol"
                    assert any(tool.get("name") == "list_proactive_tasks" for tool in body["tools"])
                    wire = json.dumps(body["input"])
                    assert "ORACLE_INVENTORY" in wire
                    assert ("ORACLE_REPLAY" in wire) == (index == 2)
                    calls = [item for item in body["input"] if item.get("type") == "function_call"]
                    results = [item for item in body["input"] if item.get("type") == "function_call_output"]
                    if index == 0:
                        assert not calls and not results
                        continue
                    call, = calls
                    result, = results
                    assert call["call_id"] == result["call_id"] == "call_inventory"
                    assert call["name"] == "list_proactive_tasks" and json.loads(call["arguments"]) == {}
                    reason, = [item for item in body["input"] if item.get("id") == "reason_1"]
                    assert reason["type"] == "reasoning" and reason["encrypted_content"] == "opaque-fixture-1"
                    assert body["input"].index(reason) < body["input"].index(call) < body["input"].index(result)
                    content, = result["output"]
                    assert content["type"] == "input_text"
                    assert json.loads(content["text"].splitlines()[-1]) == {"items": []}
                    observed.append((reason, call, result))
                assert observed[0] == observed[1]
                observations.append(observed[0])
        finally:
            fixture.close()
    assert observations[0] == observations[1], observations


@pytest.mark.parametrize("fault", ["reject", "disconnect"])
def test_independent_installed_provider_failure_recovery(legacy_root, fault):
    """Do not resubmit an accepted request or replay an incomplete provider turn."""
    if not (prefix := os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")):
        pytest.skip("installed private native release prefix not supplied")
    cli = Path(prefix).resolve() / "bin/pal"
    assert cli.is_file() and cli.with_name("pal-native").is_file()
    observations = []
    for native in (True, False):
        fixture = OperatorProvider(second_fault=fault)
        try:
            with tempfile.TemporaryDirectory(prefix="pal-fault-oracle-") as tmp:
                root = Path(tmp) / "r"
                args, env = prepare_checkout(legacy_root, cli if native else None, fixture, root)
                before, failed, after, usage = run_host(
                    args, env, root, ["ORACLE_GOOD", "ORACLE_BAD", "ORACLE_RECOVER", "/status"],
                    native=native, tag="failure", expected_failure="ORACLE_BAD",
                )
                assert_process_usage(usage, native=native, successes=2, failures=1)
                stdout, stderr = failed
                preview = "fixture reply 2" if fault == "disconnect" else ""
                if native:
                    assert stdout == preview and stderr.strip().startswith("[error] "), failed
                    terminal, = json.loads(stderr.strip().removeprefix("[error] "))
                    assert terminal["event"] == "turn_failed" and terminal["cancelled"] is False
                    assert terminal["history_accepted"] is False
                    assert terminal["extent"] == terminal["failure"]["model_extent"] == 2
                    assert terminal["failure"].get("http_status") == (400 if fault == "reject" else None)
                    assert "fixture invalid request" not in stderr
                else:
                    assert stdout.startswith(preview + "I could not repair the llm issue inline."), failed
                    assert "LLM invocation failed" in stdout and not stderr, failed
                assert "fixture reply 1" in before and "fixture reply 3" in after, (before, failed, after)
                assert len(fixture.requests) == 3
                restored, = run_host(args, env, root, ["ORACLE_RESTART"], native=native, tag="restart")
                assert "fixture reply 4" in restored and len(fixture.requests) == 4
                observed = []
                for path, body in fixture.requests:
                    assert path.endswith("/responses") and body["stream"]
                    wire = json.dumps(body["input"])
                    assert "fixture invalid request" not in wire and "LLM invocation failed" not in wire
                    assert "turn_failed" not in wire and "RemoteProtocolError" not in wire
                    assert not any(item.get("id") in {"reason_2", "msg_2"} for item in body["input"])
                    observed.append(re.findall(r"ORACLE_[A-Z]+|fixture reply [0-9]+|opaque-fixture-[0-9]+", wire))
                observations.append(observed)
        finally:
            fixture.close()
    good = ["ORACLE_GOOD", "opaque-fixture-1", "fixture reply 1", "ORACLE_BAD"]
    recovered = [*good, "ORACLE_RECOVER"]
    assert observations[0] == observations[1] == [
        ["ORACLE_GOOD"], good, recovered, [*recovered, "opaque-fixture-3", "fixture reply 3", "ORACLE_RESTART"],
    ]


@pytest.mark.parametrize("mode", ["interrupt", "interject", "same_socket"])
def test_independent_installed_tool_round_boundary(legacy_root, mode):
    """Exercise the real channel while the model has the first request."""
    from pal.channel.endpoints.socket_protocol import read_socket_message
    from pal.tty.session import SocketSession

    if not (prefix := os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")):
        pytest.skip("installed private native release prefix not supplied")
    cli = Path(prefix).resolve() / "bin/pal"
    assert cli.is_file() and cli.with_name("pal-native").is_file()

    async def exercise(root):
        sessions = []

        async def connect():
            reader, writer = await asyncio.open_unix_connection(str(root / "pal.sock"))
            peer = SocketSession(reader, writer, read_socket_message, uuid4)
            sessions.append(peer)
            return peer

        async def receive(peer, request):
            return [frame async for frame in peer.stream_response(request)]

        try:
            async with asyncio.timeout(25):
                first = await connect()
                observer = await connect()
                request = await first.send("ORACLE_FIRST")
                assert await asyncio.to_thread(entered.wait, 10)
                if mode == "interrupt":
                    receipt = await receive(observer, await observer.send("/interrupt"))
                    assert "interrupt" in str(receipt).lower() and receipt[-1]["type"] == "done", receipt
                else:
                    other = first if mode == "same_socket" else await connect()
                    followups = [await other.send("ORACLE_LATE"), await other.send("ORACLE_EXTRA")]
                    if mode == "same_socket":
                        # A read-only control can overtake the in-flight request.
                        # It does not divide pending interjections into two turns.
                        status_id = await other.send("/status")
                        followups.append(await other.send("ORACLE_AFTER"))
                        status = await receive(other, status_id)
                        assert "queued_messages" in str(status) and status[-1]["type"] == "done", status
                    queued = len(followups)
                    # Join actual ingress on both implementations before releasing the model.
                    while True:
                        status = await receive(observer, await observer.send("/status"))
                        text = "".join(frame.get("text", "") for frame in status)
                        if (json.loads(text)["queued_messages"] == queued if native else "**Queued messages**: 2" in text):
                            break
                        await asyncio.sleep(.02)
                assert len(fixture.requests) == 1
                release.set()
                reply = await receive(first, request)
                if mode == "interrupt":
                    assert reply[-1]["finish_reason"] == "interrupted", reply
                    assert "fixture reply" not in str(reply)
                else:
                    assert reply[-1]["finish_reason"] == "stop" and "fixture reply 2" in str(reply), reply
                    for item in followups:
                        ack = await receive(other, item)
                        assert ack[-1]["type"] == "done", ack
                        if mode == "same_socket":
                            assert len(ack) == 1 and not ack[0].get("text"), ack
                        else:
                            assert "active conversation" in str(ack), ack
                        assert "fixture reply" not in str(ack)
        finally:
            release.set()
            for peer in sessions:
                await peer.aclose()

    # The legacy single-connection client leaves merged request IDs unanswered.
    # Native must also terminate each of those requests.
    for native in ((True,) if mode == "same_socket" else (True, False)):
        entered, release = threading.Event(), threading.Event()
        fixture = OperatorProvider(first_tool="list_proactive_tasks", first_gate=(entered, release))
        try:
            with tempfile.TemporaryDirectory(prefix="pal-round-oracle-") as tmp:
                root = Path(tmp) / "r"
                args, env = prepare_checkout(legacy_root, cli if native else None, fixture, root)
                if native:
                    (root / "config").mkdir(exist_ok=True)
                    from tests.isolated_demo.developer.portal_candidate import declare
                    declare(root, "proactive")
                run_host(args, env, root, (), native=native, tag=mode, session=exercise)
                restored, = run_host(args, env, root, ["ORACLE_RESTART"], native=native, tag="restart")
                count = 2 if mode == "interrupt" else 3
                assert len(fixture.requests) == count and f"fixture reply {count}" in restored
                for index, (path, body) in enumerate(fixture.requests):
                    assert path.endswith("/responses")
                    items = body["input"]
                    wire = json.dumps(items)
                    assert wire.count("ORACLE_FIRST") == 1
                    assert ("ORACLE_RESTART" in wire) == (index == count - 1)
                    if not index or mode == "interrupt":
                        assert "call_inventory" not in wire and "opaque-fixture-1" not in wire
                        assert not any(text in wire for text in ("ORACLE_LATE", "ORACLE_EXTRA", "ORACLE_AFTER"))
                        continue
                    assert wire.count("ORACLE_LATE") == wire.count("ORACLE_EXTRA") == 1
                    merged, = [item for item in items if "ORACLE_LATE" in json.dumps(item)]
                    assert merged["role"] == "user" and "ORACLE_EXTRA" in json.dumps(merged)
                    assert wire.index("function_call_output") < wire.index("ORACLE_LATE") < wire.index("ORACLE_EXTRA")
                    assert "Message added to the active conversation" not in wire
                    assert "-interject-" not in wire and "/status" not in wire
                    assert wire.count("ORACLE_AFTER") == int(mode == "same_socket")
                    if mode == "same_socket":
                        merged_text = json.dumps(merged)
                        assert merged_text.index("ORACLE_EXTRA") < merged_text.index("ORACLE_AFTER")
                if native and mode == "interject":
                    run_host(args, env, root, ["/compact"], native=True, tag="archive")
                    rows = [
                        row for path in sorted((root / "data/conversation-history").glob("*.jsonl"))
                        for line in path.read_text().splitlines()
                        if (row := json.loads(line)).get("role") == "user"
                    ]
                    assert [row["text"] for row in rows] == [
                        "ORACLE_FIRST", "ORACLE_LATE", "ORACLE_EXTRA", "ORACLE_RESTART"
                    ], rows
                    assert len({row["message_id"] for row in rows}) == 4
                    assert len({row["turn_id"] for row in rows[:3]}) == 1
                    assert all(row["timestamp"] for row in rows)
        finally:
            release.set()
            fixture.close()


def prepare_native_plugins(cli, root, env, with_local_tools):
    # Legacy provisioning writes its own builtin manifests. Provision the
    # installed versions only after that step, as on a migrated private root.
    script = dedent("""
        import json
        from pathlib import Path
        import sys

        from pal.memory.storage import MemoryStorage
        from pal.plugins.layout import first_install
        from pal.plugins.private_state import split
        from pal.wizard.runtime import WizardService

        service = WizardService()
        root = Path(sys.argv[1])
        registration = service.provision_runtime(
            display_name="PalV2 Stub", runtime_root=root, db_filename="pal.sqlite3", pal_entrypoint="pal.main",
        )
        service.provision_builtin_plugins(registration)
        MemoryStorage(root).create_initial()
        (root / "config").mkdir(exist_ok=True)
        split(root)
        enabled = sys.argv[2] == "yes"
        plan = first_install()
        plan.update(execution=enabled, memory_writes=enabled)
        with (root / "config/native_tool_providers.json").open("w") as stream:
            json.dump(plan, stream)
    """)
    subprocess.run([cli.with_name("python"), "-I", "-c", script, root, "yes" if with_local_tools else "no"],
                   env=env, cwd=root.parent, check=True, timeout=30)


def test_independent_installed_plugin_schemas(legacy_root):
    """Compare the actual Responses declarations, including nested validation rules."""
    if not (prefix := os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")):
        pytest.skip("installed private native release prefix not supplied")
    cli = Path(prefix).resolve() / "bin/pal"
    surfaces = []
    for artifact in (None, cli):
        fixture = OperatorProvider(first_tool="list_proactive_tasks")
        try:
            with tempfile.TemporaryDirectory(prefix="pal-schema-") as tmp:
                root = Path(tmp) / "r"
                args, env = prepare_checkout(legacy_root, artifact, fixture, root)
                if artifact:
                    prepare_native_plugins(artifact, root, env, with_local_tools=True)
                replies = run_host(args, env, root, ["ORACLE_SCHEMA"], native=bool(artifact), tag="schemas")
                assert "fixture reply 2" in replies[0]
                assert len(fixture.requests) == 2
                prefix_rows = fixture.requests[0][1]["input"][:2]
                assert fixture.requests[1][1]["input"][:2] == prefix_rows
                assert [row["role"] for row in prefix_rows] == ["system", "developer"]
                system, developer = (row["content"][0]["text"] for row in prefix_rows)
                if artifact:
                    from tests.isolated_demo.developer.resident_preamble import section
                    for key in ("system_map", "source_of_truth", "prompt_context_policy", "priority", "core_policies"):
                        assert system.count(section(key)) == 1
                    for key in ("operating_guidance", "repository_guidance", "tool_guidance", "skill_guide"):
                        assert developer.count(section(key)) == 1
                    assert developer.count("<memory_guide>") == 1
                    assert "<pal_defaults" not in developer
                    assert str(root / "data/conversation-history") in developer
                else:
                    for key in ("system_map", "tool_policy"):
                        assert system.count(f"<{key}>") == 1
                    for key in ("operating_guidance", "task_flow", "tool_routing", "tool_efficiency",
                                "memory_guide", "skill_guide", "knowledge_storage_boundary"):
                        assert developer.count(f"<{key}>") == 1
                tools = fixture.requests[0][1]["tools"]
                assert fixture.requests[1][1]["tools"] == tools
                assert all(body["max_output_tokens"] == 8192 for _, body in fixture.requests)
                index = {tool["name"]: tool for tool in tools}
                assert len(index) == len(tools)
                surfaces.append(index)
        finally:
            fixture.close()

    legacy, resident = surfaces
    assert legacy.keys() - resident.keys() == {"read_tool"}
    assert resident.keys() - legacy.keys() == {"man_tool", "read_result_snapshot"}
    assert resident["man_tool"]["parameters"] == legacy["read_tool"]["parameters"]
    assert resident["call_tool"]["parameters"] == legacy["call_tool"]["parameters"]
    assert resident["search_tools"]["parameters"]["properties"]["facets"] == (
        legacy["search_tools"]["parameters"]["properties"]["facets"]
    )
    # The original edit contract required a published read. Model only the
    # documented current-file change, then compare every field recursively.
    expected_edit = json.loads(json.dumps(legacy["edit_file"]["parameters"]))
    fields = expected_edit["$defs"]["FileEditItem"]["properties"]
    assert "line_hint" not in fields
    fields["line_hint"] = {
        "anyOf": [{"maximum": 2**63 - 1, "minimum": 1, "type": "integer"}, {"type": "null"}],
        "default": None,
        "description": "Optional approximate 1-based line for recovery. Never selects among duplicate matches.",
    }
    fields["old_string"]["description"] = (
        "Exact current text including whitespace. Include enough context for a unique match."
    )
    expected_edit["properties"]["edits"]["description"] = (
        "Replacements matched against the same current file. No prior read_file call required. "
        "Valid items apply; failed or overlapping items are reported without applying them."
    )
    assert resident["edit_file"]["parameters"] == expected_edit
    plugins = legacy.keys() - {"read_tool", "call_tool", "search_tools"}
    assert {"remember_memory", "update_memory", "run_shell", "show_emotion"} <= plugins
    for alias in sorted(plugins - {"run_shell", "edit_file"}):
        assert resident[alias]["parameters"] == legacy[alias]["parameters"], alias
    # Basic and enhanced shell handlers share the frozen public route.
    # Validate the full new schema and the legacy argument subset separately.
    canonical = Path(__file__).resolve().parents[3] / "python/pal/execution/native_direct.json"
    shell = next(row for row in json.loads(canonical.read_text()) if row["alias"] == "run_shell")
    assert resident["run_shell"]["parameters"] == shell["input_schema"]
    assert resident["run_shell"]["description"] == shell["description"]
    before, after = (surface["run_shell"]["parameters"] for surface in surfaces)
    assert before["required"] == after["required"] == ["cmd"]
    assert after["properties"].keys() - before["properties"].keys() == {"wait_ms", "tty", "sudo"}
    assert before["properties"].keys() <= after["properties"].keys()
    for alias in ("stdin", "target"):
        assert before["properties"][alias]["anyOf"] == after["properties"][alias]["anyOf"]
    assert after["properties"]["tty"]["default"] is after["properties"]["sudo"]["default"] is False


def run_discovery_queries(legacy_root, cli, queries):
    fixture = OperatorProvider(discovery_queries=queries)
    try:
        with tempfile.TemporaryDirectory(prefix="pal-discovery-") as tmp:
            root = Path(tmp) / "r"
            args, env = prepare_checkout(legacy_root, cli, fixture, root)
            if cli:
                prepare_native_plugins(cli, root, env, with_local_tools=True)
            replies = run_host(args, env, root, ["ORACLE_SEARCH"], native=bool(cli), tag="discovery")
            assert "fixture reply 2" in replies[0] and len(fixture.requests) == 2
            rows = [row for row in fixture.requests[1][1]["input"] if row.get("type") == "function_call_output"]
            assert len(rows) == len(queries)
            results = {row["call_id"]: json.loads(row["output"][0]["text"]) for row in rows}
            return [results[f"call_search_{i}"] for i in range(len(queries))]
    finally:
        fixture.close()


def _published_contract(frozen):
    """Translate the pinned Python oracle. Compare the native result verbatim."""
    expected = deepcopy(frozen)
    alias = expected["alias"]
    # The scheduler owns these access modes. Check the exact source mode
    # and require the field to be absent from the published contract.
    mode = {
        "manage_channel_endpoint": "exclusive",
        "rescan_plugins": "exclusive",
        "inspect_package_status": "owner_managed",
        "prepare_package": "owner_managed",
        "install_package": "owner_managed",
        "uninstall_plugin": "owner_managed",
    }.get(alias, "shared")
    assert expected["execution"].pop("lifecycle_access") == mode
    if alias == "upsert_checklist":
        expected["use_when"] = (
            "Unless the user specifies otherwise, use before the first mutation in work with multiple "
            "delivery phases, long execution, or resumption needs. Keep steps short, concrete and user-readable. "
            "Update when phases materially change. Batch updates with independent useful calls. "
            "Routine edits and Bunshin workflows need no extra checklist. Use actual results to verify "
            "completion. Never perform work just to clear a checklist."
        )
    elif alias == "read_skill":
        old = "The skill is already known to apply and its manual is needed for execution (use inject_skill directly)."
        assert expected["do_not_use_when"].startswith(old)
        expected["do_not_use_when"] = (
            "When the skill applies and its manual is needed for execution, invoke inject_skill through call_tool."
            + expected["do_not_use_when"].removeprefix(old)
        )
    return expected


def _published_hits(result):
    return [_published_contract(hit) for hit in result["hits"]]


def test_independent_installed_discovery_results(legacy_root):
    prefix = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if not prefix:
        pytest.skip("installed private native release prefix not supplied")
    queries = (
        {"domain": "avatar"},
        {"domain": "checklist"},
        {"domain": "checklist", "query": "read_checklist", "facets": True},
        {"domain": "checklist", "query": "progres"},
        {"domain": "skills", "query": "read_skill"},
        {"query": "read_checklist", "namespace": "inspect"},
        {"query": "checklist progress", "facets": True},
        {"domain": "core", "query": "observe_core"},
    )
    legacy = run_discovery_queries(legacy_root, None, queries)
    resident = run_discovery_queries(legacy_root, Path(prefix).resolve() / "bin/pal", queries)
    assert legacy[0]["directory"]["domain"] == "emotion"
    assert legacy[2]["hits"][0]["alias"] == "read_checklist"
    assert legacy[3]["suggestions"][0]["contract"]["alias"] == "read_checklist"
    assert legacy[4]["hits"][0]["alias"] == "read_skill"
    assert not legacy[5]["hits"] and legacy[5]["suggestions"][0]["contract"]["alias"] == "read_checklist"
    assert legacy[6]["omitted_weaker_count"] > 0
    assert legacy[7]["hits"][0]["alias"] == "observe_core"
    for query, before, after in zip(queries, legacy, resident, strict=True):
        before = dict(before, hits=_published_hits(before))
        if "suggestions" in before:
            before["suggestions"] = [
                dict(row, contract=_published_contract(row["contract"])) for row in before["suggestions"]
            ]
        assert before.keys() == after.keys(), query
        for key in before:
            if key == "usage_hint":
                # Human wording changed with man_tool. Check that navigation
                # still identifies the actual entry point.
                assert after[key] and "read_tool" not in after[key]
                if "read_tool" in before[key]:
                    assert "man_tool" in after[key]
            else:
                assert before[key] == after[key], (query, key)


def test_independent_installed_model_discovery(legacy_root):
    prefix = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if not prefix:
        pytest.skip("installed private native release prefix not supplied")
    queries = ({"domain": "llm", "query": "inspect_llm"}, {"domain": "llm", "query": "current model usage"})
    legacy = run_discovery_queries(legacy_root, None, queries)
    resident = run_discovery_queries(legacy_root, Path(prefix).resolve() / "bin/pal", queries)
    for before, after in zip(legacy, resident, strict=True):
        assert [item["alias"] for item in before["hits"]] == ["inspect_llm"]
        # The frozen catalogue predates the active-only default and selectors.
        expected, = _published_hits(before)
        assert expected["input_contract"]["properties"] == {}
        expected["input_contract"]["properties"] = {
            "endpoint_id": {"type": "string", "minLength": 1}, "all_endpoints": {"type": "boolean"},
        }
        expected["purpose"] = (
            "Inspect LLM capabilities, limits and usage for the active endpoint by default. Set endpoint_id for one endpoint "
            "or all_endpoints=true to list all. Thinking and total usage are runtime-wide."
        )
        expected["use_when"] = expected["use_when"].replace("Takes no arguments and always returns the same snapshot. ", "")
        assert [expected] == after["hits"]
        assert before["applied_filters"] == after["applied_filters"]
        assert before["total_count"] == after["total_count"]


def test_independent_installed_plugin_discovery(legacy_root):
    prefix = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if not prefix:
        pytest.skip("installed private native release prefix not supplied")
    names = ("list_plugins", "inspect_plugin", "inspect_package_status", "rescan_plugins", "prepare_package", "install_package", "uninstall_plugin")
    queries = tuple({"domain": "plugin", "query": name} for name in names)
    legacy = run_discovery_queries(legacy_root, None, queries)
    resident = run_discovery_queries(legacy_root, Path(prefix).resolve() / "bin/pal", queries)
    for name, before, after in zip(names, legacy, resident, strict=True):
        assert [item["alias"] for item in before["hits"]] == [name]
        assert _published_hits(before) == after["hits"]
        assert before["applied_filters"] == after["applied_filters"]
        assert before["total_count"] == after["total_count"]


def test_independent_installed_package_status(legacy_root, plugin_inspector):
    from tests.test_native_plugin_management import installed_services

    root, url, invoke, _ = plugin_inspector
    with installed_services(root, url, "checklist", management=True):
        jobs = root / "packages/jobs"
        records = root / "packages/records"
        jobs.mkdir(parents=True, exist_ok=True)
        records.mkdir(exist_ok=True)
        for index in range(22):
            path = jobs / f"{index:032x}.json"
            path.write_text(json.dumps(dict(job_id=path.stem, status="running" if index == 21 else "failed")))
            os.utime(path, (100 + index, 100 + index))
        (records / "builtin-checklist.json").write_text('{"name":"checklist","stage":"ready"}')
        queries = [{}, {"job_id": "0"*32, "wait_ms": 5000}, {"job_id": "f"*32}]
        source = dedent("""
            import json, sys
            from pathlib import Path
            from types import SimpleNamespace
            sys.path.insert(0, sys.argv[1])
            from pal.packages.jobs import PackageJobs
            manager = PackageJobs(SimpleNamespace(runtime_root=Path(sys.argv[2]), package_lifecycle=None))
            print(json.dumps([manager.status(**args) for args in json.loads(sys.argv[3])]))
        """)
        expected = subprocess.check_output(
            [sys.executable, "-I", "-c", source, str(legacy_root / "src"), str(root), json.dumps(queries)],
            text=True, timeout=20,
        )
        assert [json.loads(invoke("inspect_package_status", **query)) for query in queries] == json.loads(expected)


def test_independent_installed_package_prepare(legacy_root, plugin_inspector):
    from tests.test_native_plugin_management import installed_services

    root, url, invoke, _ = plugin_inspector
    oracle = root.parent / "legacy-prepare"
    oracle.mkdir(mode=0o700)
    source = dedent("""
        import json, sys
        from pathlib import Path
        from types import SimpleNamespace
        sys.path.insert(0, sys.argv[1])
        from pal.packages.jobs import PackageJobs
        manager = PackageJobs(SimpleNamespace(runtime_root=Path(sys.argv[2]), package_lifecycle=None))
        try:
            print(json.dumps(manager.start("prepare", name="checklist", kind="builtin", wait_ms=5000)))
        finally:
            manager.shutdown()
    """)
    expected = json.loads(subprocess.check_output(
        [sys.executable, "-I", "-c", source, str(legacy_root / "src"), str(oracle)],
        text=True, timeout=20,
    ))
    with installed_services(root, url, "checklist", management=True):
        actual = json.loads(invoke("prepare_package", name="checklist", kind="builtin", wait_ms=5000))
        for record in (expected, actual):
            assert len(bytes.fromhex(record.pop("job_id"))) == 16
            assert 0 < record.pop("started_at") <= record["result"].pop("updated_at") <= record.pop("finished_at")
        assert actual == expected


def test_independent_installed_plugin_uninstall(legacy_root, plugin_inspector):
    from tests.test_native_plugin_management import _uninstall_fixture, installed_services

    root, url, invoke, _ = plugin_inspector
    oracle = root.parent / "legacy-uninstall"
    oracle.mkdir(mode=0o700)
    source = dedent("""
        import json, sys
        from pathlib import Path
        from types import SimpleNamespace
        sys.path.insert(0, sys.argv[1])
        from pal.packages.jobs import PackageJobs
        manager = PackageJobs(SimpleNamespace(runtime_root=Path(sys.argv[2]), package_lifecycle=None))
        from pal.packages.service import PackageService
        manager.service = PackageService(Path(sys.argv[2]))
        try:
            print(json.dumps(manager.start("uninstall", name="demo", purge_data=sys.argv[3]=="1", wait_ms=5000)))
        finally:
            manager.shutdown()
    """)
    with installed_services(root, url, "checklist", management=True):
        for base in (oracle, root):
            _uninstall_fixture(base, ["data/demo"])
            (base / "data/demo").mkdir(parents=True)
        operations = {}
        for purge in (False, False, True):
            expected = json.loads(subprocess.check_output(
                [sys.executable, "-I", "-c", source, str(legacy_root / "src"), str(oracle), str(int(purge))],
                text=True, timeout=20,
            ))
            actual = json.loads(invoke("uninstall_plugin", name="demo", purge_data=purge, wait_ms=5000))
            for base, record in ((oracle, expected), (root, actual)):
                assert record["status"] == "ready", record
                assert len(bytes.fromhex(record.pop("job_id"))) == 16
                assert 0 < record.pop("started_at") <= record["finished_at"]
                result = record["result"]
                assert 0 < result.pop("updated_at") <= record.pop("finished_at")
                operation = result.pop("operation_id")
                assert len(bytes.fromhex(operation)) == 16
                assert operations.setdefault(base, operation) == operation
                retired = base / "packages/previous/plugin/demo" / ("uninstall-" + operation)
                assert result.pop("retired_path") == str(retired)
                assert retired.exists() == (not purge)
                assert (base / "data/demo").exists() == (not purge)
            assert actual == expected


def test_independent_installed_failure_discovery(legacy_root):
    prefix = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if not prefix:
        pytest.skip("installed private native release prefix not supplied")
    queries = ({"domain": "failure", "query": "inspect_failure"}, {"domain": "failure", "query": "recent errors"})
    legacy = run_discovery_queries(legacy_root, None, queries)
    resident = run_discovery_queries(legacy_root, Path(prefix).resolve() / "bin/pal", queries)
    for before, after in zip(legacy, resident, strict=True):
        assert [item["alias"] for item in before["hits"]] == ["inspect_failure"]
        assert _published_hits(before) == after["hits"]
        assert before["applied_filters"] == after["applied_filters"]
        assert before["total_count"] == after["total_count"]


def test_independent_installed_channel_inventory(legacy_root):
    prefix = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if not prefix:
        pytest.skip("installed private native release prefix not supplied")
    cli = Path(prefix).resolve() / "bin/pal"
    names = ("inspect_channel_state", "list_channel_endpoints", "inspect_channel_endpoint", "send_channel_message", "send_channel_attachment", "manage_channel_endpoint", "set_channel_endpoint_auth_material")
    calls = ({"name": names[0]}, {"name": names[1]},
             {"name": names[2], "args": {"name": "socket_default"}},
             {"name": names[2], "args": {"name": "null"}},
             {"name": names[3], "args": {"name": "null", "message": "offline"}})

    def observe(binary):
        fixture = OperatorProvider(discovery_queries=calls, discovery_tool="call_tool")
        try:
            with tempfile.TemporaryDirectory(prefix="pal-channels-") as tmp:
                root = Path(tmp) / "r"
                args, env = prepare_checkout(legacy_root, binary, fixture, root)
                if binary:
                    prepare_native_plugins(binary, root, env, with_local_tools=True)
                replies = run_host(args, env, root, ["ORACLE_SEARCH"], native=bool(binary), tag="channel")
                assert "fixture reply 2" in replies[0] and len(fixture.requests) == 2
                results = {row["call_id"]: row["output"][0]["text"] for row in fixture.requests[1][1]["input"]
                           if row.get("type") == "function_call_output"}
                state = json.loads(results["call_search_0"].removeprefix("Channel hub:\n"))
                listing = json.loads(results["call_search_1"].removeprefix("Channel endpoints:\n"))
                assert state["diagnostics"].pop("observed_at")
                assert [row["channel_kind"] for row in listing["items"]] == ["null", "socket"]
                details = []
                for index in (2, 3):
                    row = json.loads(results[f"call_search_{index}"].removeprefix("Channel endpoint:\n"))
                    assert row["diagnostics"].pop("observed_at")
                    assert row["endpoint_id"] == calls[index]["args"]["name"]
                    if index == 2:
                        for obj, key in ((row, "binding_key"), (row["auth"], "socket_path"), (row["health"], "socket_path")):
                            assert obj.pop(key) == str(root / "pal.sock")
                    details.append(row)
                from uuid import UUID
                accepted = json.loads(results["call_search_4"].removeprefix("Channel message accepted:\n"))
                assert UUID(accepted.pop("message_id")).version == 4
                assert accepted == {"channel_id": "null", "status": "accepted"}
                return state, listing, details, accepted
        finally:
            fixture.close()

    assert observe(None) == observe(cli)
    queries = tuple({"domain": "channel", "query": name} for name in names)
    before = run_discovery_queries(legacy_root, None, queries)
    after = run_discovery_queries(legacy_root, cli, queries)
    for name, left, right in zip(names, before, after, strict=True):
        assert [hit["alias"] for hit in left["hits"]] == [name]
        assert _published_hits(left) == right["hits"]


def test_independent_installed_channel_auth(legacy_root):
    prefix = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if not prefix:
        pytest.skip("installed private native release prefix not supplied")
    calls = tuple({"name": "set_channel_endpoint_auth_material",
                   "args": {"name": name, "material": {"fixture": "offline-private"}}}
                  for name in ("null", "socket_default"))

    def observe(binary):
        fixture = OperatorProvider(discovery_queries=calls, discovery_tool="call_tool")
        try:
            with tempfile.TemporaryDirectory(prefix="pal-auth-") as tmp:
                root = Path(tmp) / "r"
                args, env = prepare_checkout(legacy_root, binary, fixture, root)
                if binary:
                    prepare_native_plugins(binary, root, env, with_local_tools=True)
                replies = run_host(args, env, root, ["ORACLE_SEARCH"], native=bool(binary), tag="channel-auth")
                assert "fixture reply 2" in replies[0] and len(fixture.requests) == 2
                results = {row["call_id"]: row["output"][0]["text"] for row in fixture.requests[1][1]["input"]
                           if row.get("type") == "function_call_output"}
                values = []
                for i, call in enumerate(calls):
                    text = results[f"call_search_{i}"]
                    assert "offline-private" not in text
                    value = json.loads(text.removeprefix("Channel endpoint auth material updated:\n"))
                    assert value["endpoint_id"] == call["args"]["name"] and value["accepted_keys"] == ["fixture"]
                    if i:
                        assert value.pop("socket_path") == str(root / "pal.sock")
                    values.append(value)
                return values
        finally:
            fixture.close()

    assert observe(None) == observe(Path(prefix).resolve() / "bin/pal")


def test_independent_installed_channel_attachment(legacy_root, tmp_path):
    prefix = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if not prefix:
        pytest.skip("installed private native release prefix not supplied")
    file = tmp_path / "note.txt"
    file.write_text("offline fixture")
    calls = ({"name": "send_channel_attachment", "args": {"path": str(file), "caption": "hello world"}},)

    async def session(root):
        from pal.channel.endpoints.socket_protocol import pack_socket_message, read_socket_message
        reader, writer = await asyncio.open_unix_connection(str(root / "pal.sock"))
        try:
            writer.write(pack_socket_message({"type": "user_message", "text": "ORACLE_SEARCH",
                                              "request_id": "fixture-attach", "attachments": []}))
            await writer.drain()
            frames = []
            while True:
                frame = await asyncio.wait_for(read_socket_message(reader), timeout=15)
                frames.append(frame)
                if frame["type"] in {"done", "error"} or (frame["type"] == "llm_done" and frame.get("finish_reason") not in {None, "tool_calls"}):
                    return frames
        finally:
            writer.close()
            await writer.wait_closed()

    for binary in (None, Path(prefix).resolve() / "bin/pal"):
        with tempfile.TemporaryDirectory(prefix="pal-attach-") as tmp:
            root = Path(tmp) / "r"
            fixture = OperatorProvider(discovery_queries=calls, discovery_tool="call_tool")
            try:
                args, env = prepare_checkout(legacy_root, binary, fixture, root)
                if binary:
                    prepare_native_plugins(binary, root, env, with_local_tools=True)
                frames = run_host(args, env, root, [], session=session, native=bool(binary), tag="attachment")
                item, = [frame for frame in frames if frame["type"] == "attachment"]
                assert item == {"type": "attachment", "path": str(file.resolve()), "file_name": "note.txt",
                                "caption": "hello world", "mime_type": "text/plain", "request_id": "fixture-attach"}
                assert "fixture reply 2" in str(frames) and len(fixture.requests) == 2
                text, = [row["output"][0]["text"] for row in fixture.requests[1][1]["input"]
                         if row.get("type") == "function_call_output"]
                assert text == "Queued attachment for delivery: note.txt."
            finally:
                fixture.close()


@pytest.mark.parametrize("scenario", ["unattributed", "empty", "different_profile"])
def test_independent_installed_memory_state(legacy_root, scenario):
    from tests.isolated_demo.developer.test_native_l3_inventory import seed

    prefix = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if not prefix:
        pytest.skip("installed private native release prefix not supplied")
    cli = Path(prefix).resolve() / "bin/pal"
    name = "inspect_memory_state"

    def observe(binary):
        fixture = OperatorProvider(discovery_queries=({"name": name},), discovery_tool="call_tool")
        try:
            with tempfile.TemporaryDirectory(prefix="pal-memory-state-") as tmp:
                root = Path(tmp) / "r"
                args, env = prepare_checkout(legacy_root, binary, fixture, root)
                if binary:
                    prepare_native_plugins(binary, root, env, with_local_tools=True)
                if scenario == "unattributed":
                    seed(root)
                elif scenario == "different_profile":
                    from pal.memory.storage import MemoryStorage
                    storage = MemoryStorage(root)
                    storage.create_initial()
                    repo = storage.open()
                    try:
                        repo.database.execute_sql("INSERT INTO memory_embedding_space VALUES (1,?,NULL)",
                                                  (json.dumps({"model_name": "foreign"}),))
                    finally:
                        repo.close()
                replies = run_host(args, env, root, ["ORACLE_SEARCH"], native=bool(binary), tag="memory-state")
                assert "fixture reply 2" in replies[0] and len(fixture.requests) == 2
                text, = [row["output"][0]["text"] for row in fixture.requests[1][1]["input"]
                         if row.get("type") == "function_call_output" and row["call_id"] == "call_search_0"]
                assert text.startswith("Memory hub:\n"), text
                state = json.loads(text.removeprefix("Memory hub:\n"))
                assert state["diagnostics"].pop("observed_at")
                assert state["diagnostics"]["partial"] is False and state["l1_count"] == 1
                expected = {
                    "fact_count": 1, "case_count": 1, "topic_count": 2, "ready_embeddings": 1,
                    "pending_embeddings": 1, "stale_embeddings": 1, "failed_embeddings": 7,
                }
                if scenario != "unattributed":
                    expected = dict.fromkeys(expected, 0)
                assert state["active_provider"]["counts"] == expected
                assert state["active_provider"]["read_only"] is (scenario != "empty")
                assert "fixture 错误" not in text
                return state
        finally:
            fixture.close()

    before, after = observe(None), observe(cli)
    # Only the selected SQLite provider has an actual installed mount in this fixture.
    assert before["available_l3_providers"] == ["null_l3", "sqlite_vec_l3"]
    assert after["available_l3_providers"] == ["sqlite_vec_l3"]
    before["available_l3_providers"].remove("null_l3")
    assert before == after
    if scenario != "unattributed":
        return
    queries = ({"domain": "memory", "query": name},)
    legacy, = run_discovery_queries(legacy_root, None, queries)
    native, = run_discovery_queries(legacy_root, cli, queries)
    assert [hit["alias"] for hit in legacy["hits"]] == [name]
    assert _published_hits(legacy) == native["hits"]


def test_independent_installed_memory_history(legacy_root):
    from contextlib import closing

    from pal.memory.storage import MemoryStorage
    from tests.test_native_revision_archive import _revision

    prefix = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if not prefix:
        pytest.skip("installed private native release prefix not supplied")
    cli = Path(prefix).resolve() / "bin/pal"
    name = "read_memory_history"
    calls = tuple({"name": name, "args": args} for args in (
        {"mem_ref": "case:next", "query": "ignore", "limit": 1},
        {"query": "Explicit interfaces"}, {"query": "中文", "limit": 2},
        {"query": "pending"}, {"mem_ref": "fact:deleted"},
    ))

    def observe(binary):
        fixture = OperatorProvider(discovery_queries=calls, discovery_tool="call_tool")
        try:
            with tempfile.TemporaryDirectory(prefix="pal-history-") as tmp:
                root = Path(tmp) / "r"
                args, env = prepare_checkout(legacy_root, binary, fixture, root)
                if binary:
                    prepare_native_plugins(binary, root, env, with_local_tools=True)
                storage = MemoryStorage(root)
                storage.create_initial()
                with closing(storage.open()) as repo:
                    _revision(repo, "case:old", ("case:next",))
                    storage.flush_revisions(repo)
                    _revision(repo, "case:next", title="Pending original")
                    _revision(repo, "fact:deleted", title="Pending deleted")
                with storage.connection(write=True) as db:
                    db.execute("INSERT INTO deleted_memories VALUES ('fact:deleted','now')")
                replies = run_host(args, env, root, ["ORACLE_SEARCH"], native=bool(binary), tag="memory-history")
                assert "fixture reply 2" in replies[0] and len(fixture.requests) == 2
                outputs = {row["call_id"]: row["output"][0]["text"] for row in fixture.requests[1][1]["input"]
                           if row.get("type") == "function_call_output"}
                values = []
                for i in range(len(calls)):
                    raw = outputs[f"call_search_{i}"]
                    assert "original_index" not in raw and raw.startswith("Historical memory originals:\n"), raw
                    value = json.loads(raw.split("\n", 1)[1])
                    assert value["historical"] is True
                    assert all(item["document"]["extra"]["big"] == 2**100 for item in value["items"])
                    values.append(value)
                assert [len(value["items"]) for value in values] == [2, 1, 2, 1, 0]
                return values
        finally:
            fixture.close()

    assert observe(None) == observe(cli)
    queries = ({"domain": "memory", "query": name},)
    legacy, = run_discovery_queries(legacy_root, None, queries)
    native, = run_discovery_queries(legacy_root, cli, queries)
    assert [hit["alias"] for hit in legacy["hits"]] == [name]
    assert _published_hits(legacy) == native["hits"]


def test_independent_installed_authorized_commit(legacy_root):
    from tests.isolated_demo.developer.test_native_memory_review_control import SEED, _legacy, _provider_rows

    prefix = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if not prefix:
        pytest.skip("installed private native release prefix not supplied")
    cli = Path(prefix).resolve() / "bin/pal"
    batch = "mr_b60db4f712907164c652"
    calls = ({"name": "commit_memory_candidates", "args": {"batch_id": batch}},) * 2

    def observe(binary):
        fixture = OperatorProvider(discovery_queries=calls, discovery_tool="call_tool")
        try:
            with tempfile.TemporaryDirectory(prefix="pal-commit-") as tmp:
                root = Path(tmp) / "r"
                args, env = prepare_checkout(legacy_root, binary, fixture, root)
                if binary:
                    prepare_native_plugins(binary, root, env, with_local_tools=True)
                seed = SEED.replace("storage.initialize()", "storage.create_initial()").replace("'fixture-memory'", "'sqlite_vec_l3'")
                assert _legacy(root, seed, "authorized")["own"]["batch_id"] == batch
                run_host(args, env, root, ["ORACLE_SEARCH"], native=bool(binary), tag="memory-commit")
                outputs = [row["output"][0]["text"] for row in fixture.requests[1][1]["input"]
                           if row.get("type") == "function_call_output"]
                assert len(outputs) == 2 and outputs[0] == outputs[1], outputs
                assert outputs[0].startswith("Memory review batch commit:\n") and "private" not in outputs[0], outputs
                rows = _provider_rows(root)
                assert len(rows["receipts"]) == len(rows["facts"]) == 1
                ref, = json.loads(outputs[0].split("\n", 1)[1])["references"]
                assert ref.startswith("fact:") and outputs[0].count(ref) == 2
                return json.loads(outputs[0].replace(ref, "fact:fixture").split("\n", 1)[1])
        finally:
            fixture.close()

    assert observe(None) == observe(cli)


def test_independent_installed_dreaming_service(legacy_root):
    from pal.memory.storage import MemoryStorage

    prefix = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if not prefix:
        pytest.skip("installed private native release prefix not supplied")
    cli = Path(prefix).resolve() / "bin/pal"
    name = "manage_memory_dreaming"
    queries = ({"domain": "memory", "query": name},)
    legacy, = run_discovery_queries(legacy_root, None, queries)
    native, = run_discovery_queries(legacy_root, cli, queries)
    assert [hit["alias"] for hit in legacy["hits"]] == [name]
    assert _published_hits(legacy) == native["hits"]
    calls = tuple({"name": name, "args": args} for args in (
        {}, {"operation": "config"}, {"operation": "report", "run_id": "missing"},
        {"operation": "resume", "run_id": "missing"}, {"operation": "configure", "config": {"neighbors": 9}},
    ))

    def observe(binary):
        fixture = OperatorProvider(discovery_queries=calls, discovery_tool="call_tool")
        try:
            with tempfile.TemporaryDirectory(prefix="pal-dreaming-") as tmp:
                root = Path(tmp) / "r"
                args, env = prepare_checkout(legacy_root, binary, fixture, root)
                if binary:
                    prepare_native_plugins(binary, root, env, with_local_tools=True)
                MemoryStorage(root).create_initial()
                replies = run_host(args, env, root, ["ORACLE_SEARCH"], native=bool(binary), tag="dreaming")
                assert "fixture reply 2" in replies[0] and len(fixture.requests) == 2
                rows = {row["call_id"]: row["output"][0]["text"] for row in fixture.requests[1][1]["input"]
                        if row.get("type") == "function_call_output"}
                assert len(rows) == len(calls)
                values = {}
                for i in range(len(calls)):
                    text = rows[f"call_search_{i}"]
                    if binary and i == 3:
                        # Resume is a mutation. An unknown run has no effect
                        # and needs a concrete recovery instruction.
                        message, metadata = text.split("\n\nTool result metadata: ")
                        assert "run_id does not exist" in message
                        assert 'manage_memory_dreaming(operation="status")' in message
                        assert json.loads(metadata) == {"kind": "rejected", "effect": "not_started",
                                                        "retry": "correct_input", "error_code": "run_not_found"}
                        continue
                    assert text.startswith("Dreaming:\n"), text
                    values[i] = json.loads(text.split("\n", 1)[1])
                if not binary:
                    assert values.pop(3) == {"status": "not_found", "run_id": "missing"}
                assert values[0]["status"] == "idle" and values[2]["status"] == "not_found"
                assert values[4]["current_configuration"]["neighbors"] == 9
                return values
        finally:
            fixture.close()

    assert observe(None) == observe(cli)
