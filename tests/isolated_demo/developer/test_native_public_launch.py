"""The real independent native bundle owns public `pal run` and configuration routes."""
from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile

import pytest

from pal.foundation import PalV2Database
from pal.foundation.sidecar import pack_sidecar_message, read_sidecar_message_sync
from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
from pal.llm.repository import LLMEndpointRepository, RuntimeSettingRepository
from pal.llm.secret_store import EncryptedFileSecretStore, SecretRef
from tests.isolated_demo.developer.test_native_active_tools import _start_model_server, _text_reply, _tool_calls_reply
from tests.isolated_demo.developer.test_native_bundle_deployment import DECLARATION


@pytest.mark.parametrize("explicit", [True, False])
def test_public_launcher_handoff_enters_native_resident_run(tmp_path, explicit):
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build or not (Path(build) / "pal-native").is_file():
        pytest.skip("private standalone native bundle not built")
    source = Path(__file__).resolve().parents[3] / "src"
    prefix = tmp_path / "installed"
    installed = subprocess.run(["cmake", "--install", str(Path(build).resolve()),
                                "--prefix", str(prefix), "--component", "NativeBootstrap"],
                               capture_output=True, text=True, timeout=30)
    assert installed.returncode == 0, (installed.stdout, installed.stderr)
    binary = prefix / "bin" / "pal-native"
    assert binary.is_file()
    root = tmp_path / "runtime"
    root.mkdir(mode=0o700)
    check = """
import sys
from pathlib import Path
source, binary, root, explicit = sys.argv[1:]
sys.path.insert(0, source)
from pal.main import main
from pal import native_launch
native_launch.sysconfig.get_path = lambda name: str(Path(binary).parent) if name == "scripts" else None
actual = native_launch.os.execv
def replace(path, argv):
    assert set(k for k in sys.modules if k.startswith("pal.")) == {
        "pal.main", "pal.native_launch", "pal.cli_paths",
    }, sorted(k for k in sys.modules if k.startswith("pal."))
    assert "_pal_native_resident" not in sys.modules
    assert argv == [binary, "run", "--runtime-root", root,
                    "--installed-language-python", str(Path(sys.executable).absolute()),
                    "--installed-language-path", str(Path(source).resolve())], argv
    actual(path, argv)
native_launch.os.execv = replace
sys.argv = ["pal", "run", "--runtime-root", root] + (["--native-core"] if explicit == "1" else [])
raise SystemExit(main())
"""
    env = dict(os.environ)
    for key in ("LD_LIBRARY_PATH", "DYLD_LIBRARY_PATH", "DYLD_FALLBACK_LIBRARY_PATH"):
        env.pop(key, None)
    result = subprocess.run([sys.executable, "-I", "-c", check, str(source), str(binary), str(root), str(int(explicit))],
                            env=env, capture_output=True, text=True, timeout=10)
    assert result.returncode == 1, (result.stdout, result.stderr)
    events = [json.loads(line) for line in result.stdout.splitlines() if line.strip()]
    assert any(
        event.get("event") == "error" and event.get("stage") in {"database", "installed_language_registry"}
        for event in events
    ), events
    assert not (root / "pal.sqlite3").exists()


def test_public_launcher_runs_full_native_resident_dialogue_and_tools_end_to_end(tmp_path):
    """Public `pal run` execs the installed `pal-native run`, serves a real turn with native file tools, and exits cleanly."""
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build or not (Path(build) / "pal-native").is_file():
        pytest.skip("private standalone native bundle not built")
    source = Path(__file__).resolve().parents[3] / "src"
    prefix = tmp_path / "installed"
    installed = subprocess.run(["cmake", "--install", str(Path(build).resolve()),
                                "--prefix", str(prefix), "--component", "NativeBootstrap"],
                               capture_output=True, text=True, timeout=30)
    assert installed.returncode == 0, (installed.stdout, installed.stderr)
    binary = prefix / "bin" / "pal-native"

    _exercise_installed_tools(tmp_path, binary, source)


def test_release_prefix_runs_installed_cli_with_native_tools(tmp_path):
    prefix = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if not prefix:
        pytest.skip("private wheel and NativeBootstrap release prefix not supplied")
    _exercise_installed_tools(tmp_path, Path(prefix).resolve() / "bin/pal-native", None)


def _assert_resident_images(pid, binary):
    if not sys.platform.startswith("linux"):
        return
    process = Path("/proc") / str(pid)
    assert (process / "exe").samefile(binary)
    images = binary.parent.parent / "lib/pal-native"
    paths = {Path(fields[5]) for line in (process / "maps").read_text().splitlines()
             if len(fields := line.split(maxsplit=5)) == 6 and fields[5].startswith("/")}
    assert not any(path.name.startswith("_pal_native_resident.") for path in paths)
    for name in ("libpal_native_ir", "libpal_native_model_host", "pal_model_openai_completion",
                 "pal_model_default_assembly", "pal_model_common_strategies",
                 "libpal_native_python_channel_image"):
        expected = (images / f"{name}.so").resolve(strict=True)
        assert {p for p in paths if p.name.split(".")[0] == name} == {expected}, name


def _exercise_installed_tools(tmp_path, binary, source):
    work = Path(tempfile.mkdtemp(prefix="pr-", dir="/tmp"))
    root = work / "rt"
    root.mkdir(mode=0o700)
    target_file = tmp_path / "note.txt"
    target_file.write_text("hello from native run\n", encoding="utf-8")
    requests: list[dict] = []
    replies = [
        _tool_calls_reply("r1", [("call_read_1", "read_file", {"file_path": str(target_file)})]),
        _text_reply("r2", "Read note.txt cleanly."),
    ]

    def respond(payload: dict) -> dict:
        idx = len(requests)
        requests.append(payload)
        return replies[idx]

    server, url = _start_model_server(respond)
    try:
        init = subprocess.run([str(binary), "init-storage", "--runtime-root", str(root)],
                              capture_output=True, text=True, timeout=30)
        assert init.returncode == 0, (init.stdout, init.stderr)
        db = PalV2Database(root / "pal.sqlite3")
        try:
            db.initialize((LLMEndpointModel, PalRuntimeSettingModel))
            LLMEndpointRepository().upsert(
                provider="openai", model_id="resident", wire_shape="openai_completion", base_url=url,
                auth_kind="api_key_ref", credential_ref="RUN_KEY", thinking_levels_blob=["off"],
                default_thinking_level="off", capabilities_blob=DECLARATION if source is not None else {},
            )
            RuntimeSettingRepository().set_active_llm_endpoint_id("openai-resident")
            EncryptedFileSecretStore(root / "secrets.json").set_secret(SecretRef("RUN_KEY"), "sk-native-run")
        finally:
            db.close()

        sock_path = root / "resident.sock"
        import sqlite3
        with sqlite3.connect(root / "pal.sqlite3") as conn:
            conn.execute(
                "INSERT INTO channel_endpoints("
                "endpoint_id, channel_kind, binding_key, enabled, max_message_chars, preferred_parse_mode, "
                "segment_by_default, preserve_code_blocks, supports_typing, supports_receipt_marker, "
                "supports_message_edit, binding_metadata, send_policy_blob, created_at, updated_at, detached_at"
                ") VALUES ('local-run', 'socket', ?, 1, NULL, NULL, 0, 1, 0, 0, 0, '{}', '{}', "
                "'2026-12-12T00:00:00+00:00', '2026-12-12T00:00:00+00:00', NULL)",
                (str(sock_path),),
            )
            conn.commit()
        (root / "config").mkdir(parents=True, exist_ok=True)
        (root / "config" / "native_tool_providers.json").write_text(
            json.dumps({"expose_discovery_builtins": True, "modules": ["pal.execution.native_tools"]}),
            encoding="utf-8",
        )

        launcher = """
import sys
from pathlib import Path
source, binary, root = sys.argv[1:]
sys.path.insert(0, source)
from pal.main import main
from pal import native_launch
native_launch.sysconfig.get_path = lambda name: str(Path(binary).parent) if name == "scripts" else None
sys.argv = ["pal", "run", "--runtime-root", root]
raise SystemExit(main())
"""
        env = {**os.environ, "NO_PROXY": "127.0.0.1,localhost"}
        for key in ("LD_LIBRARY_PATH", "DYLD_LIBRARY_PATH", "DYLD_FALLBACK_LIBRARY_PATH"):
            env.pop(key, None)
        if source is None:
            env.pop("PYTHONPATH", None)
            env.pop("PYTHONHOME", None)
            cli = str(binary.with_name("pal"))
            # Exercise an existing undeclared row through the installed wizard.
            # Keep, no edits, no extra endpoints, accept image, active, save.
            settings = [cli, "setup", "--llm", "--runtime-root", str(root)]
            answers = "y\nn\nn\n\n1\n"
            cancelled = subprocess.run(settings, input=answers + "n\n", env=env, capture_output=True, text=True, timeout=30)
            assert cancelled.returncode == 1 and "Save LLM configuration?" in cancelled.stdout
            with sqlite3.connect(root / "pal.sqlite3") as conn:
                original = conn.execute("SELECT capabilities_blob FROM llm_endpoints WHERE endpoint_id = 'openai-resident'").fetchone()
                assert "native_model" not in json.loads(original[0])
            setup = subprocess.run(settings, input=answers + "y\n", env=env, capture_output=True, text=True, timeout=30)
            assert setup.returncode == 0 and "pal.v1:default_assembly:openai_completion" in setup.stdout, (setup.stdout, setup.stderr)
            with sqlite3.connect(root / "pal.sqlite3") as conn:
                assert conn.execute("SELECT context_window, max_output_tokens, credential_ref FROM llm_endpoints "
                                    "WHERE endpoint_id = 'openai-resident'").fetchone() == (None, None, "RUN_KEY")
            command = [cli, "run", "--runtime-root", str(root)]
        else:
            command = [sys.executable, "-I", "-c", launcher, str(source), str(binary), str(root)]
        proc = subprocess.Popen(
            command,
            env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        )
        try:
            assert proc.stdout is not None
            ready_line = proc.stdout.readline()
            ready = json.loads(ready_line)
            assert ready.get("event") == "ready", (ready, proc.stderr.read() if proc.stderr else "")

            def send_turn(text: str, request_id: str) -> list[dict]:
                frames: list[dict] = []
                with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as conn:
                    conn.settimeout(30.0)
                    conn.connect(str(sock_path))
                    conn.sendall(pack_sidecar_message({"type": "user_message", "request_id": request_id, "text": text, "attachments": []}))
                    with conn.makefile("rb") as stream:
                        while True:
                            frame = read_sidecar_message_sync(stream)
                            frames.append(frame)
                            if frame.get("type") in {"llm_done", "done", "error"}:
                                break
                return frames

            frames = send_turn("Read note.txt", "req-1")
            assert any(f.get("type") == "text_delta" and "Read note.txt cleanly." in str(f.get("text") or "") for f in frames), frames
            assert frames[-1].get("type") in {"llm_done", "done"}, frames
            _assert_resident_images(proc.pid, binary)
            quit_frames = send_turn("/quit", "req-quit")
            assert quit_frames[-1].get("type") == "done", quit_frames
            remaining_stdout, stderr = proc.communicate(timeout=20)
            assert proc.returncode == 0, (remaining_stdout, stderr)
            closed_events = [json.loads(line) for line in remaining_stdout.splitlines() if line.strip()]
            assert any(ev.get("event") == "closed" and ev.get("common_resident") is True for ev in closed_events), closed_events
            from pal.memory.persistence.journal import ResidentJournalStore
            journal = ResidentJournalStore(root, read_only=True)
            try:
                turns = journal.read()["modules"]["memory"]["payload"]["l1_turns"]
                receipts = [part for turn in turns for msg in turn["messages"] for part in msg["parts"]
                            if part["kind"] == "tool_result" and part["call_id"] == "call_read_1"]
                assert len(receipts) == 1 and receipts[0]["effect"] == "applied"
            finally:
                journal.close()
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=5)
    finally:
        server.shutdown()
        server.server_close()
        shutil.rmtree(work, ignore_errors=True)

    assert len(requests) == 2
    tool_msgs = [json.dumps(m.get("content")) for m in requests[1].get("messages", []) if m.get("role") == "tool"]
    assert any("hello from native run" in text for text in tool_msgs), tool_msgs


def public_configuration(binary, *argv):
    source = Path(__file__).resolve().parents[3] / "src"
    check = """
import sys
from pathlib import Path
source, binary, *argv = sys.argv[1:]
sys.path.insert(0, source)
from pal.main import main
from pal import native_launch
native_launch.sysconfig.get_path = lambda name: str(Path(binary).parent) if name == "scripts" else None
actual = native_launch.os.execv
def replace(path, argv):
    assert set(k for k in sys.modules if k.startswith("pal.")) == {
        "pal.main", "pal.native_launch", "pal.cli_paths", "pal.cli_arguments",
    }, sorted(k for k in sys.modules if k.startswith("pal."))
    assert "_pal_native_resident" not in sys.modules
    actual(path, argv)
native_launch.os.execv = replace
sys.argv = ["pal", *argv]
raise SystemExit(main())
"""
    env = dict(os.environ)
    for key in ("LD_LIBRARY_PATH", "DYLD_LIBRARY_PATH", "DYLD_FALLBACK_LIBRARY_PATH"):
        env.pop(key, None)
    return subprocess.run([sys.executable, "-I", "-c", check, str(source), str(binary), *map(str, argv)],
                          env=env, capture_output=True, text=True, timeout=15)


def test_public_configuration_handoff_without_python_owner(tmp_path):
    import json
    from tests.isolated_demo.developer.test_native_endpoint_inspect import seed as seed_endpoints
    from tests.isolated_demo.developer.test_native_identity_inspect import _create, _seed
    from tests.isolated_demo.developer.test_native_l3_inventory import seed as seed_memory

    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build or not (Path(build) / "pal-native").is_file():
        pytest.skip("private standalone native bundle not built")
    prefix = tmp_path / "installed"
    installed = subprocess.run(["cmake", "--install", str(Path(build).resolve()),
                                "--prefix", str(prefix), "--component", "NativeBootstrap"],
                               capture_output=True, text=True, timeout=30)
    assert installed.returncode == 0, (installed.stdout, installed.stderr)
    binary = prefix / "bin/pal-native"
    root = tmp_path / "runtime"
    root.mkdir(mode=0o700)
    seed_endpoints(root)
    _create(root / "pal.sqlite3")
    _seed(root / "pal.sqlite3")
    seed_memory(root)
    patch = tmp_path / "patch.json"
    patch.write_text('{"model_name":"fixture"}')
    before = (root / "pal.sqlite3").read_bytes()

    routes = [
        ("identity", "show", "--timeout-seconds=2"),
        ("identity", "refresh"),
        ("control", "status"),
        ("memory", "providers"),
        ("memory", "inspect", "sqlite_vec_l3"),
        ("memory", "swap", "sqlite_vec_l3"),
        ("memory", "swap-status", "fixture-job"),
        ("memory", "swap-cancel", "fixture-job"),
        ("memory", "swap-resume", "fixture-job"),
        ("memory", "embedding", "plan", f"--patch-file={patch}"),
        ("memory", "embedding", "status"),
        ("core", "cache-reminder", "show"),
        ("llm", "list", "--all"),
    ]
    for route in routes:
        args = (*route, "--runtime-root", str(root), "--json")
        direct_args = [str(binary), *args]
        # Native parser itself uses separate option values; the public
        # argument adapter accepts the established argparse spellings.
        direct_args = [part for value in direct_args for part in (
            value.split("=", 1) if value.startswith("--") and "=" in value else [value])]
        direct = subprocess.run(direct_args, capture_output=True, text=True, timeout=15)
        actual = public_configuration(binary, *args)
        expected_code = 2 if route in {("identity", "refresh"), ("control", "status"), ("memory", "swap", "sqlite_vec_l3"), ("memory", "swap-status", "fixture-job"), ("memory", "swap-cancel", "fixture-job"), ("memory", "swap-resume", "fixture-job")} else 0
        assert actual.returncode == direct.returncode == expected_code, (route, actual, direct)
        assert json.loads(actual.stdout) == json.loads(direct.stdout), route
        assert (root / "pal.sqlite3").read_bytes() == before

    # An explicit empty patch is a typed refusal, never a read success.
    result = public_configuration(binary, "core", "cache-reminder", "configure", "--runtime-root", root, "--json")
    assert result.returncode == 2 and json.loads(result.stdout)["stage"] == "input", result
    assert (root / "pal.sqlite3").read_bytes() == before

    # Explicit human settings patch uses the same native owner and
    # only the accepted settings change, never a Python implementation.
    result = public_configuration(binary, "core", "cache-reminder", "configure", "--runtime-root", str(root),
                                  "--json", "--mode=keep-alive", "--no-enabled", "--lead-seconds=+٠_٤٥")
    assert result.returncode == 0, result
    assert json.loads(result.stdout)["state"]["lead_seconds"] == 45
    state = public_configuration(binary, "core", "cache-reminder", "show", "--runtime-root", root, "--json")
    assert json.loads(state.stdout)["state"] == json.loads(result.stdout)["state"]
    assert not (root / "config.toml").exists() and not (root / "memory/embedding-migration.json").exists()


def test_public_configuration_selected_missing_executable_does_not_fall_back(tmp_path):
    import json
    binary = tmp_path / "pal-native"
    binary.symlink_to(tmp_path / "absent")
    root = tmp_path / "root"
    root.mkdir()
    (root / "pal.sqlite3").touch()
    result = public_configuration(binary, "memory", "embedding", "status", "--runtime-root", root, "--json")
    assert result.returncode == 2 and json.loads(result.stdout)["outcome"] == "not_applied", result
    assert not (root / "packages").exists() and not (root / "memory").exists()


def test_public_endpoint_delete_uses_the_native_offline_owner(tmp_path):
    import shutil
    from tests.isolated_demo.developer.test_native_endpoint_mutation import (
        diagnostic, dump_state, legacy_delete, setup,
    )
    from pal.packages.process import runtime_lease

    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build or not (Path(build) / "pal-native").is_file():
        pytest.skip("private standalone native bundle not built")
    prefix = tmp_path / "installed"
    installed = subprocess.run(["cmake", "--install", str(Path(build).resolve()),
                                "--prefix", str(prefix), "--component", "NativeBootstrap"],
                               capture_output=True, text=True, timeout=30)
    assert installed.returncode == 0, (installed.stdout, installed.stderr)
    binary = prefix / "bin/pal-native"
    root = tmp_path / "root"
    legacy = tmp_path / "legacy"
    setup(root)
    shutil.copytree(root, legacy)
    before = dump_state(root)

    # A real held owner lease is a refusal, not permission to retry via
    # the historical Python repository or change a live configuration.
    with runtime_lease(root):
        refusal = public_configuration(binary, "llm", "delete", "fixture-z", "--runtime-root", root)
    assert refusal.returncode == 2 and not refusal.stdout
    assert diagnostic(refusal)["stage"] == "root_lock"
    assert dump_state(root) == before

    actual = public_configuration(binary, "llm", "delete", "--runtime-root", root, " fixture-z ")
    oracle = legacy_delete(legacy, " fixture-z ")
    assert actual.returncode == oracle.returncode == 0, (actual, oracle)
    assert actual.stdout == oracle.stdout
    assert dump_state(root) == dump_state(legacy)
    assert all(row[0] != "fixture-z" for row in dump_state(root)[0])
    assert not any(key in {"active_llm_endpoint_id", "think_level:fixture-z"}
                   for key, _, _ in dump_state(root)[1])

    refusal = public_configuration(binary, "llm", "delete", "fixture-z", "--runtime-root", root)
    assert refusal.returncode == 2 and not refusal.stdout
    assert diagnostic(refusal)["stage"] == "missing"
    assert dump_state(root) == dump_state(legacy)

    # A selected broken install does not re-enter the portable repository.
    broken = tmp_path / "broken"
    broken.mkdir()
    missing = broken / "pal-native"
    missing.symlink_to(broken / "absent")
    refusal = public_configuration(missing, "llm", "delete", "fixture-disabled", "--runtime-root", root)
    assert refusal.returncode == 2 and not refusal.stdout
    assert "configuration executable is unavailable" in refusal.stderr
    assert dump_state(root) == dump_state(legacy)


def test_public_native_endpoint_declaration_and_presentation(tmp_path):
    import json
    from pal.packages.process import runtime_lease
    from tests.isolated_demo.developer.test_native_endpoint_mutation import diagnostic, dump_state, setup
    from tests.isolated_demo.developer.test_native_endpoint_insert import declaration, row
    from tests.isolated_demo.developer.test_native_endpoint_presentation import endpoint_rows

    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build or not (Path(build) / "pal-native").is_file():
        pytest.skip("private standalone native bundle not built")
    prefix = tmp_path / "installed"
    installed = subprocess.run(["cmake", "--install", str(Path(build).resolve()),
                                "--prefix", str(prefix), "--component", "NativeBootstrap"],
                               capture_output=True, text=True, timeout=30)
    assert installed.returncode == 0, (installed.stdout, installed.stderr)
    binary = prefix / "bin/pal-native"
    root = tmp_path / "runtime"
    setup(root)
    before = dump_state(root)
    candidate = tmp_path / "endpoint declaration.json"
    declared = declaration()
    candidate.write_text(json.dumps(declared, ensure_ascii=False))

    args = ("llm", "add", f"--declaration={candidate}", "--runtime-root", root)
    with runtime_lease(root):
        refusal = public_configuration(binary, *args)
    assert refusal.returncode == 2 and diagnostic(refusal)["stage"] == "root_lock"
    assert dump_state(root) == before
    actual = public_configuration(binary, *args)
    assert actual.returncode == 0, actual
    assert row(root) == declared
    assert dump_state(root)[1:] == before[1:]
    assert endpoint_rows(root).keys() == {"fixture-new", *[item[0] for item in before[0]]}
    inserted = dump_state(root)
    duplicate = public_configuration(binary, *args)
    assert duplicate.returncode == 2 and diagnostic(duplicate)["stage"] == "exists"
    assert dump_state(root) == inserted

    updated = public_configuration(binary, "llm", "update", "--runtime-root", root, "fixture-new",
                                   "--display-name=新名字", "--clear-notes", "--priority=-5")
    assert updated.returncode == 0, updated
    actual_row = endpoint_rows(root)["fixture-new"]
    assert actual_row["display_name"] == "新名字" and actual_row["notes"] is None and actual_row["priority"] == -5
    assert actual_row["model_id"] == declared["model_id"] and actual_row["base_url"] == declared["base_url"]
    assert dump_state(root)[1:] == before[1:]
    after = dump_state(root)

    for invalid in (
        ("--priority", "1", "--priority", "2"),
        ("--clear-notes", "--clear-notes"),
        ("--notes", "value", "--clear-notes"),
        ("--wire-shape", "openai_response"),
        ("--runtime-root", root, "--priority", "1"),
    ):
        refusal = public_configuration(binary, "llm", "update", "fixture-new", "--runtime-root", root, *invalid)
        assert refusal.returncode == 2 and dump_state(root) == after, refusal
    refusal = public_configuration(binary, "llm", "add", "--runtime-root", root,
                                   "--declaration", candidate, "--declaration", candidate)
    assert refusal.returncode == 2 and dump_state(root) == after
    missing = tmp_path / "uninstalled" / "pal-native"
    for args in (
        ("llm", "add", "--declaration", candidate, "--runtime-root", root),
        ("llm", "update", "fixture-new", "--notes", "not applied", "--runtime-root", root),
    ):
        refusal = public_configuration(missing, *args)
        assert refusal.returncode == 2 and "configuration executable is unavailable" in refusal.stderr
        assert dump_state(root) == after


def test_installed_tools_eval(tmp_path):
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build or not (Path(build) / "pal-native").is_file():
        pytest.skip("private standalone native bundle not built")
    source = Path(__file__).resolve().parents[3] / "src"
    prefix = tmp_path / "installed"
    installed = subprocess.run(["cmake", "--install", str(Path(build).resolve()),
                                "--prefix", str(prefix), "--component", "NativeBootstrap"],
                               capture_output=True, text=True, timeout=30)
    assert installed.returncode == 0, (installed.stdout, installed.stderr)
    binary = prefix / "bin" / "pal-native"

    work = tmp_path
    root = work / "rt"
    root.mkdir(mode=0o700)
    target_file = tmp_path / "note.txt"
    target_file.write_text("hello from native run\n", encoding="utf-8")
    requests: list[dict] = []
    replies = [
        _tool_calls_reply("r1", [("call_read_1", "read_file", {"file_path": str(target_file)})]),
        _text_reply("r2", "Read note.txt cleanly."),
    ]

    def respond(payload: dict) -> dict:
        idx = len(requests)
        requests.append(payload)
        return replies[idx]

    server, url = _start_model_server(respond)
    try:
        init = subprocess.run([str(binary), "init-storage", "--runtime-root", str(root)],
                              capture_output=True, text=True, timeout=30)
        assert init.returncode == 0, (init.stdout, init.stderr)
        db = PalV2Database(root / "pal.sqlite3")
        try:
            db.initialize((LLMEndpointModel, PalRuntimeSettingModel))
            LLMEndpointRepository().upsert(
                provider="openai", model_id="resident", wire_shape="openai_completion", base_url=url,
                auth_kind="api_key_ref", credential_ref="RUN_KEY", thinking_levels_blob=["off"],
                default_thinking_level="off", capabilities_blob=DECLARATION,
            )
            RuntimeSettingRepository().set_active_llm_endpoint_id("openai-resident")
            EncryptedFileSecretStore(root / "secrets.json").set_secret(SecretRef("RUN_KEY"), "sk-native-run")
        finally:
            db.close()


        (root / "config").mkdir(exist_ok=True)
        (root / "config/native_tool_providers.json").write_text(json.dumps({
            "expose_discovery_builtins": True, "modules": ["pal.execution.native_tools"],
        }))
        from pal.eval_tools import DEFAULT_TOOLS_BENCHMARK

        manifest = json.loads(DEFAULT_TOOLS_BENCHMARK.read_text())
        repair = next(row for row in manifest["cases"] if row["category"] == "enum_repair")
        manifest.update(repetitions=1, reasoning="off", cases=[manifest["cases"][0], repair, next(row for row in manifest["cases"] if row["category"] == "direct_indirect")])
        spec = tmp_path / "spec.json"
        spec.write_text(json.dumps(manifest))
        output = tmp_path / "report.json"
        replies.extend([
            _tool_calls_reply("r3", [("man", "man_tool", {"name": "search_tools"})]),
            _tool_calls_reply("r4", [("search", "search_tools", {"namespace": "inspect", "query": "file"})]),
            _text_reply("r5", "Done"),
            _tool_calls_reply("r6", [("find", "search_tools", {"namespace": "inspect", "module_id": "execution",
                                                              "query": "execution runtime state"})]),
            _tool_calls_reply("r7", [("inspect", "call_tool", {"name": "inspect_execution_state", "args": {}})]),
            _text_reply("r8", "Inspected"),
        ])
        launcher = """
import sys
from pathlib import Path
source, binary, *args = sys.argv[1:]
sys.path.insert(0, source)
from pal import native_launch, main
native_launch.installed_executable = lambda: Path(binary)
sys.argv = ["pal", "eval", "tools", *args]
code = main.main()
for module in ("pal.runtime_app", "pal.bootstrap.service", "pal.llm.runtime", "pal.core.runtime", "pal.execution.runtime"):
    assert module not in sys.modules, module
raise SystemExit(code)
"""
        command = [sys.executable, "-I", "-c", launcher, str(source), str(binary),
                   "--runtime-root", str(root), "--manifest", str(spec), "--output", str(output)]
        refused = subprocess.run([*command, "--endpoint-id", "absent"], capture_output=True, text=True, timeout=30)
        assert refused.returncode and "failed at endpoint" in refused.stderr, refused
        assert not output.exists() and not requests
        reply = subprocess.run(command, capture_output=True, text=True, timeout=30)
        assert output.exists(), (reply.stdout, reply.stderr, len(requests))
        report = json.loads(output.read_text())
        # A partial manifest does not satisfy the global acceptance thresholds.
        assert reply.returncode == 2 and not json.loads(reply.stdout)["passed"], reply
        read, repaired, inspected = report["runs"]
        assert read["calls"][0]["effect"] == "applied" and read["eventual_correct"]
        assert repaired["seed_call"]["result_kind"] == "rejected" and repaired["enum_repaired"]
        assert report["actual_endpoint_ids"] == ["openai-resident"]
        assert report["actual_model_ids"] == ["resident"]
        assert report["metrics"]["tool_description_tokens_estimate"] > 0
        assert len(requests) == 8 and len(repaired["usage"]) == 3
        assert "inspect_execution_state" not in json.dumps(requests[5]["tools"])
        assert "inspect_execution_state" in requests[6]["messages"][-1]["content"][0]["text"]
        assert inspected["eventual_correct"], inspected
        snapshot = json.loads(requests[7]["messages"][-1]["content"][0]["text"])
        assert snapshot["module_count"] == snapshot["search_only_tool_count"] == 1
        assert snapshot["native_tool_count"] == len(requests[5]["tools"])
        assert snapshot["tool_count"] == snapshot["capability_count"] == snapshot["native_tool_count"] + 1
        assert "Observed result" in json.dumps(requests[2])
        assert "sk-native-run" not in output.read_text()
    finally:
        server.shutdown()
        server.server_close()
