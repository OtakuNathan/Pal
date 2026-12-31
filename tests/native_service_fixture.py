"""Installed service fixture with a private socket and offline model peer."""
from contextlib import contextmanager
import json
import os
from pathlib import Path
import shutil
import signal
import socket
import sqlite3
import subprocess
import tempfile
import time

import pytest

from pal.foundation.sidecar import pack_sidecar_message, read_sidecar_message_sync
from tests.isolated_demo.developer.test_native_active_tools import _read_ready_event, wait_for_initial_devices
from tests.isolated_demo.developer.test_native_bundle_deployment import _seed


def confirmed_socket_reset(path: Path) -> None:
    """Confirm a reset on the same connection that received the offer."""
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as conn:
        conn.settimeout(20)
        conn.connect(str(path))
        with conn.makefile("rb") as stream:
            def send(request_id, command):
                conn.sendall(pack_sidecar_message({
                    "type": "user_message", "request_id": request_id, "text": command, "attachments": [],
                }))
                frames = []
                while True:
                    frame = read_sidecar_message_sync(stream)
                    assert frame["request_id"] == request_id
                    frames.append(frame)
                    if frame["type"] in {"done", "error", "llm_done"}:
                        assert frame["type"] == "done", frames
                        return frames

            confirm = send("offer", "/reset")[0]["text"].splitlines()[-1]
            assert confirm.startswith("/reset confirm ")
            send("confirm", confirm)


def render_probe(root: Path, name: str) -> None:
    """Build a real attachment in the fixture site without registering against its live state."""
    prefix = Path(os.environ["PAL_NATIVE_RELEASE_TEST_PREFIX"]).absolute()
    site = root / "fixture-site"
    folder = site / "pal/plugins_builtin" / name
    service = "register_service_native_tools" if 'registration = "service.v1"' in (folder / "plugin.toml").read_text() else "register_native_tools"
    (folder / "sidecar.py").write_text(
        f"from pal.plugins_builtin.{name}.native_tools import {service} as register\n"
        "from pal.plugins.tool_sidecar import serve_plugin\n"
        f"serve_plugin({name!r}, register)\n"
    )
    with tempfile.TemporaryDirectory(dir=root) as stage:
        for flag in ("revision", "custom", "confirm-policy"):
            if (root / flag).exists():
                shutil.copyfile(root / flag, Path(stage) / flag)
        output = subprocess.check_output(
            [prefix / "bin/python", "-B", folder / "sidecar.py", "--describe"],
            env={"PAL_PLUGIN_STATE": stage, "PYTHONPATH": os.pathsep.join([str(prefix / "lib/pal-native"), str(site)])},
        )
    assert json.loads(output)["provider"] == name
    (folder / "sidecar.json").write_bytes(output)


def checklist_probe(directory: Path) -> Path:
    folder = directory / "probe_checklist"
    shutil.copytree(directory / "checklist", folder)
    manifest = folder / "plugin.toml"
    manifest.write_text(manifest.read_text().replace("checklist", folder.name))
    return folder / "native_tools.py"


class ServiceDiagnostics:
    """Read ordered receipts without draining or seeking the child's log."""

    def __init__(self):
        self._source = None

    def bind(self, process, log) -> None:
        self._source = (process, log)
        self._offset = 0

    def wait(self, text: str, *, deadline: float) -> None:
        assert self._source is not None, "service diagnostics have not been bound"
        process, log = self._source
        # A positioned read leaves the child's write offset alone. Consume
        # through this receipt only, even if the next one is already visible.
        target = text.encode()
        evidence = bytearray()
        while time.monotonic() < deadline:
            exited = process.poll() is not None
            chunk = os.pread(log.fileno(), 65536, self._offset + len(evidence))
            if chunk:
                start = max(0, len(evidence) - len(target) + 1)
                evidence.extend(chunk)
                index = evidence.find(target, start)
                if index >= 0:
                    self._offset += index + len(target)
                    return
            elif exited:
                break
            else:
                time.sleep(0.01)
        pytest.fail(f"Missing {text!r}, last diagnostics: {bytes(evidence[-1800:])!r}")


@contextmanager
def installed_services(root, url, *plugins, restart=False, management=False, execution=False, shell_execution=False,
                       memory=False, public_cli=False, package_fixture=None, channel_fixture=None, endpoint_fixture=None,
                       passive_plugins=(), observation_plugins=None, role_models=False, host_plan=None, state_fixture=None, ready_event=None, closed_event=None, memcheck_dir=None, diagnostics=None,
                       expected_unresolved_effects=None, live_diagnostics=None, wait_devices=True):
    location = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if not location:
        pytest.skip("requires an isolated installation")
    prefix = Path(location).absolute()
    python = prefix / "bin/python"
    site = Path(subprocess.check_output(
        [python, "-I", "-c", "import pal, pathlib; print(pathlib.Path(pal.__file__).parents[1])"], text=True,
    ).strip())
    assert site.is_relative_to(prefix)
    env = {k: v for k, v in os.environ.items() if not k.startswith("PAL_NATIVE_") and k not in {"PYTHONPATH", "PYTHONHOME"}}
    env.update(PAL_SYNTHETIC_HOST_KEY="private-fixture-key", NO_PROXY="127.0.0.1,localhost")
    package_site = site
    if package_fixture:
        package_site = root / "fixture-site"
        if not restart:
            shutil.copytree(site / "pal", package_site / "pal")
            builtins = package_site / "pal/plugins_builtin"
            previous = set(builtins.iterdir())
            package_fixture(builtins)
            for folder in sorted(set(builtins.iterdir()) - previous):
                if (folder / "native_tools.py").is_file() and not (folder / "sidecar.py").exists():
                    render_probe(root, folder.name)
    if not restart:
        with sqlite3.connect(_seed(root, url)) as conn:
            if "web_search" in plugins:
                conn.execute("""CREATE TABLE web_search_providers(provider_id TEXT PRIMARY KEY,provider_kind TEXT,
                    display_name TEXT,enabled INTEGER,priority INTEGER,settings_blob TEXT,auth_material_blob TEXT,
                    notes TEXT,created_at TEXT,updated_at TEXT)""")
            conn.execute("UPDATE llm_endpoints SET context_window=65536")
            conn.execute("DELETE FROM channel_endpoints")
            conn.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                         ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0,
                          "{}", "{}", "created", "original", None))
            if endpoint_fixture:
                endpoint_fixture(conn)
            if channel_fixture:
                channel_fixture(root, conn)
        if memory:
            from tests.isolated_demo.developer.test_native_memory_index_refresh import SEED
            from tests.isolated_demo.developer.test_native_memory_review_control import _legacy

            _legacy(root, SEED, {})
        if set(plugins) & {"skill", "artifact", "web_search", "proactive"}:
            from pal.plugins.private_state import split
            split(root)
        if state_fixture:
            state_fixture(root / "sidecars")
        (root / "config").mkdir(exist_ok=True)
        modules = [f"pal.plugins_builtin.{name}.native_tools" for name in plugins]
        if memory:
            modules.append("pal.plugins_builtin.memory.native_tools")
        if execution and shell_execution:
            raise ValueError("choose one execution provider")
        if execution:
            modules.append("pal.execution.native_tools")
        if shell_execution:
            modules.append("pal_shell_native.native_tools")
            # Exercise the same private package root as the installer.
            bundle = root / "plugins/community/remote"
            bundle.mkdir(parents=True, exist_ok=True)
            source = Path(os.environ.get("PAL_TEST_SHELL_PACKAGE", str(site)))
            if not (bundle / "plugin.toml").exists():
                shutil.copyfile(source / "plugin.toml", bundle / "plugin.toml")
            for filename in ("sidecar.json", "sidecar.py"):
                shutil.copyfile(source / filename, bundle / filename)
            for component in ("pal_shell_native", "pal_shell_remote", "pal_shell_contracts", "backend"):
                shutil.copytree(source / component, bundle / component)
        if management:
            modules.append("pal.plugins.native_tools")
        if host_plan is not None:
            (root / "config/native_tool_providers.json").write_text(json.dumps(host_plan))
        elif modules or observation_plugins:
            config = {"protocol": "pal.sidecar.v1", "providers": {name: {} for name in plugins}, "management": management}
            if package_fixture:
                for name in plugins:
                    if not (site / "pal/plugins_builtin" / name).exists():
                        config["providers"][name] = {"residency": "resident"}
            if execution or shell_execution:
                config["execution"] = True
            if role_models:
                assert "bunshin" in plugins
                config["role_models"] = {"endpoints": ["fixture-offline"], "environment": ["PAL_SYNTHETIC_HOST_KEY"]}
            for name in ("mcp", "lsp"):
                if name in plugins and (root / "plugins" / name).is_dir():
                    (root / "sidecars").mkdir(mode=0o700, exist_ok=True)
                    state = root / "sidecars" / name
                    state.mkdir(mode=0o700, exist_ok=True)
                    shutil.copytree(root / "plugins" / name, state / "plugins" / name)
            if "lsp" in plugins and (clangd := shutil.which("clangd")):
                binaries = root / "lsp-fixture-bin"
                binaries.mkdir(mode=0o700)
                (binaries / "clangd").symlink_to(Path(clangd).resolve())
                config["providers"]["lsp"] = {"executable_directories": [str(binaries)]}
            if shell_execution:
                config["providers"]["remote"] = {}
            for consumer, provider, service in (
                ("mcp", "artifact", "artifact.read.v1"),
                ("skill", "mcp", "pal.declared-skills.v1"),
                ("skill", "lsp", "pal.declared-skills.v1"),
                ("skill", "web_fetch", "pal.declared-skills.v1"),
                ("skill", "remote", "pal.declared-skills.v1"),
                ("emotion", "panel", "emotion.renderers.v1"),
                ("dreaming", "proactive", "schedule.silent.v1"),
                ("proactive", "bunshin", "workflows.scheduled.v1"),
                ("skill", "bunshin", "workflows.background.v1"),
            ):
                if consumer in plugins and provider in config["providers"]:
                    config.setdefault("links", []).append({"consumer": consumer, "provider": provider, "service": service})
            if memory:
                config["memory"] = True
            for name, module in (observation_plugins or {}).items():
                directory = root / "plugins/community" / name
                if not (directory / "sidecar.py").exists():
                    (directory / "sidecar.py").write_text("from pal.plugins.observer_sidecar import run\nrun(__file__)\n")
                    (directory / "sidecar.json").write_text(json.dumps({
                        "protocol": "pal.sidecar.v1", "provider": name, "tools": [], "observations": True,
                    }))
                config["providers"][name] = {}
            (root / "config/native_tool_providers.json").write_text(json.dumps(config))
        for name in plugins + passive_plugins + (("sqlite_vec_l3",) if memory else ()):
            manifest = root / f"plugins/_builtin/{name}/plugin.toml"
            manifest.parent.mkdir(parents=True)
            manifest.write_bytes((package_site / f"pal/plugins_builtin/{name}/plugin.toml").read_bytes())
    cmd = [prefix / "bin/pal-native", "run", "--runtime-root", root,
           "--installed-language-python", python, "--installed-language-path", site]
    if public_cli:
        assert not package_fixture
        cmd = [prefix / "bin/pal", "run", "--runtime-root", root]
    if package_fixture:
        cmd[-1:] = [package_site, "--installed-language-path", site]
    if memcheck_dir is not None:
        from scripts.native.live.benchmark_runtime import (
            compare_pydantic, mapped_images, memcheck_command, memcheck_summary, verify_images,
        )
        assert not public_cli and not package_fixture
        memcheck_dir.mkdir(mode=0o700)
        report = memcheck_dir / "resident.log"
        cmd = [*memcheck_command(report), "--track-fds=yes", *cmd]
    # A diagnostic pipe drained only at communicate() deadlocks the running
    # service once checked SDK traces exceed the pipe capacity.
    with tempfile.TemporaryFile() as log:
        proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=log, text=True, env=env, cwd=root)
        started = False
        try:
            event = _read_ready_event(proc, timeout=90 if memcheck_dir is not None else 20)
            started = True
            if ready_event is not None:
                ready_event.update(event)
            if live_diagnostics is not None:
                live_diagnostics.bind(proc, log)
            if wait_devices:
                wait_for_initial_devices(proc, log, 90 if memcheck_dir else 20)
            yield proc
            if memcheck_dir is not None:
                images = mapped_images(proc.pid)
                verify_images(images, prefix / "bin/pal-native", tools=True)
        finally:
            # A startup error is emitted before rollback completes and can
            # precede installation of the host's signal handlers.
            if started and proc.poll() is None:
                proc.send_signal(signal.SIGINT)
            try:
                out, _ = proc.communicate(timeout=90 if memcheck_dir is not None else 25)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.communicate()
                raise
            log.seek(0)
            err = log.read().decode()
            if diagnostics is not None:
                diagnostics.append(err)
            if not started and err:
                print("Failed startup diagnostic", err[-3000:])
    if memcheck_dir is not None:
        closed = [json.loads(line) for line in out.splitlines() if line.strip()]
        assert sum(event.get("event") == "closed" for event in closed) == 1
        raw = report.read_text()
        totals = memcheck_summary(raw, track_fds=True)
        evidence = {"returncode": proc.returncode, "summary": totals, "images": images}
        if any(Path(image).name.startswith("_pydantic_core.") for image in images):
            evidence["baseline"] = compare_pydantic(memcheck_dir, images, raw, python=python)
        (memcheck_dir / "evidence.json").write_text(json.dumps(evidence, indent=2))
        assert proc.returncode == 0 and not any(
            value for key, value in totals.items() if key != "still reachable"
        ), (memcheck_dir, totals)
    if expected_unresolved_effects is not None:
        assert expected_unresolved_effects and proc.returncode > 0, (out, err)
        terminal, = [json.loads(line) for line in out.splitlines() if line.strip()]
        assert terminal["event"] == "error" and terminal["stage"] == "common_resident_close"
        assert terminal["drain_clean"] is False and terminal["unresolved_effects"] == expected_unresolved_effects
        assert terminal["channel_closed"] and terminal["channel_cleanup_complete"] and terminal["channel_directory_closed"]
        assert terminal["language_retired"] and terminal["cache_owner_clean"] and terminal["remaining_hubs"] == 0
        assert not terminal["listener_failed"] and not terminal["configuration_failure"] and terminal["configuration_closed"]
        assert terminal["signal_cleanup"] == 0 and terminal["unresolved_control"] is None
        return
    assert proc.returncode == 0, (out, err)
    if closed_event is not None:
        events = [json.loads(line) for line in out.splitlines() if line.strip()]
        terminal, = [event for event in events if event["event"] == "closed"]
        closed_event.update(terminal)
