"""Installed service fixture with a private socket and offline model peer."""
from contextlib import contextmanager
import json
import os
from pathlib import Path
import shutil
import signal
import sqlite3
import subprocess

import pytest

from tests.isolated_demo.developer.test_native_active_tools import _read_ready_event
from tests.isolated_demo.developer.test_native_bundle_deployment import _seed


@contextmanager
def installed_services(root, url, *plugins, restart=False, management=False, execution=False, shell_execution=False,
                       memory=False, public_cli=False, package_fixture=None, channel_fixture=None, endpoint_fixture=None,
                       passive_plugins=(), observation_plugins=None, ready_event=None, closed_event=None, memcheck_dir=None):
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
            package_fixture(package_site / "pal/plugins_builtin")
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
        if management:
            modules.append("pal.plugins.native_tools")
        if modules or observation_plugins:
            (root / "config/native_tool_providers.json").write_text(json.dumps({"modules": modules, "observation_plugins": observation_plugins or {}}))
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
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env, cwd=root)
    started = False
    try:
        event = _read_ready_event(proc, timeout=90 if memcheck_dir is not None else 20)
        started = True
        if ready_event is not None:
            ready_event.update(event)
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
            out, err = proc.communicate(timeout=90 if memcheck_dir is not None else 25)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.communicate()
            raise
    if memcheck_dir is not None:
        closed = [json.loads(line) for line in out.splitlines() if line.strip()]
        assert sum(event.get("event") == "closed" for event in closed) == 1
        raw = report.read_text()
        totals = memcheck_summary(raw)
        evidence = {"returncode": proc.returncode, "summary": totals, "images": images}
        if any(Path(image).name.startswith("_pydantic_core.") for image in images):
            evidence["baseline"] = compare_pydantic(memcheck_dir, images, raw)
        (memcheck_dir / "evidence.json").write_text(json.dumps(evidence, indent=2))
        assert proc.returncode == 0 and not any(
            value for key, value in totals.items() if key != "still reachable"
        ), (memcheck_dir, totals)
    assert proc.returncode == 0, (out, err)
    if closed_event is not None:
        events = [json.loads(line) for line in out.splitlines() if line.strip()]
        terminal, = [event for event in events if event["event"] == "closed"]
        closed_event.update(terminal)
