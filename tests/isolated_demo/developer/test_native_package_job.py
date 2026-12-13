"""Compare native package jobs and builtin hooks against the independent legacy implementation."""
import errno
import json
import os
import subprocess
import sys
import tomllib
from pathlib import Path
from textwrap import dedent

import pytest

from tests.isolated_demo.developer.test_native_independent_legacy_wire import legacy_root  # noqa: F401
from tests.isolated_demo.developer.test_native_lr_projection import build  # noqa: F401


def test_package_job_receipts(build, legacy_root, tmp_path):
    script = dedent("""
        import json, sys, threading
        from pathlib import Path
        from types import SimpleNamespace
        sys.path.insert(0, sys.argv[1])
        from pal.packages.jobs import PackageJobs
        from pal.packages.process import PackageError

        def run(background, failed, bound, delivery_error):
            gate = threading.Event()
            calls, notices = [], []

            def prepare():
                calls.append(1)
                if background:
                    assert gate.wait(5)
                if failed:
                    raise PackageError("dependency missing")
                return {"activation": "installed_inactive"}

            def notify(record):
                notices.append(record)
                if delivery_error:
                    raise RuntimeError("channel unavailable")

            jobs = PackageJobs(SimpleNamespace(runtime_root=Path(sys.argv[2]), package_lifecycle=None))
            jobs.service = SimpleNamespace(prepare=prepare, status=lambda: {})
            try:
                first = jobs.start("prepare", wait_ms=0 if background else 5000,
                                   on_complete=notify if bound else None)
                assert (first["status"] == "running") == background
                gate.set()
                thread = jobs.threads[first["job_id"]][0]
                thread.join(5)
                assert not thread.is_alive()
                assert len(notices) == int(background and bound) and calls == [1]
                return jobs.status(first["job_id"])["jobs"][0]
            finally:
                gate.set()
                jobs.shutdown()

        for background in (False, True):
            for failed in (False, True):
                for bound in (False, True):
                    for delivery_error in (False, True):
                        if delivery_error and not (background and bound):
                            continue
                        print(json.dumps(run(background, failed, bound, delivery_error)))
    """)
    legacy = subprocess.check_output([sys.executable, "-I", "-c", script, str(legacy_root / "src"), str(tmp_path)],
                                     text=True, timeout=40)
    native = subprocess.check_output([build / "native_package_job_driver"], text=True, timeout=15)

    def normalize(line, *, python):
        record = json.loads(line)
        assert len(bytes.fromhex(record.pop("job_id"))) == 16
        assert record.pop("started_at") <= record.pop("finished_at")
        # Legacy disk records contain Python stack frames. Compare the
        # operation and notification failure messages independently.
        if python:
            for key in ("error", "notification_error"):
                if key in record:
                    record[key] = record[key].splitlines()[-1].split(": ", 1)[-1]
        return record

    expected = [normalize(row, python=True) for row in legacy.splitlines()]
    actual = [normalize(row, python=False) for row in native.splitlines()]
    assert len(expected) == 10
    # Two schedules for the same timeout, before and after the worker joins.
    assert actual == expected + expected[4:]


def test_builtin_prepare_record(build, legacy_root, tmp_path):
    script = dedent("""
        import json, sys
        from pathlib import Path
        sys.path.insert(0, sys.argv[1])
        from pal.packages.service import PackageService

        root = Path(sys.argv[2])
        result = PackageService(root).prepare("skill")
        assert result == json.loads((root / "packages/records/builtin-skill.json").read_text())
        print(json.dumps(result))
    """)
    legacy = subprocess.check_output([sys.executable, "-I", "-c", script, str(legacy_root / "src"), str(tmp_path)],
                                     text=True, timeout=30)
    source = _installed_source() / "pal/plugins_builtin"
    native = subprocess.check_output([build / "native_package_job_driver", "prepare", source], text=True, timeout=15)
    expected, actual = json.loads(legacy), json.loads(native)
    assert expected.pop("updated_at") > 0 and actual.pop("updated_at") > 0
    assert actual == expected


def _installed_source():
    return Path(subprocess.check_output(
        [sys.executable, "-I", "-c",
         "from pal.plugins.paths import _source_plugins_root; print(_source_plugins_root().parents[1])"],
        text=True, timeout=15,
    ).strip())


def _run_hook(build, root, source, name, mode="normal"):
    root.mkdir()
    command = [build / "native_package_job_driver", "hook", root, sys.executable, source, name, mode]
    return json.loads(subprocess.check_output(command, text=True, timeout=20))


def test_installed_builtin_hook_on_ff(build, legacy_root, tmp_path):
    script = dedent("""
        import json, sys
        from pathlib import Path
        sys.path.insert(0, sys.argv[1])
        from pal.packages.service import PackageService

        service = PackageService(Path(sys.argv[2]))
        print(json.dumps(service.prepare("sqlite_vec_l3", kind="builtin")))
    """)
    legacy = subprocess.check_output([sys.executable, "-I", "-c", script, str(legacy_root / "src"),
                                      str(tmp_path / "legacy")], text=True, timeout=30)
    expected = json.loads(legacy)
    assert expected.pop("updated_at") > 0
    same = _run_hook(build, tmp_path / "same", legacy_root / "src", "sqlite_vec_l3")
    assert same["record"].pop("updated_at") > 0
    assert same["record"] == expected

    source = _installed_source()
    actual = _run_hook(build, tmp_path / "native", source, "sqlite_vec_l3")
    assert actual["ticks"] > 0
    record = actual["record"]
    assert actual["items"] == [record]
    assert record["verify_result"]["sqlite_vec_version"]
    # The native distribution ships a newer plugin. Verify the field
    # against that release's authoritative manifest, keeping all other fields.
    manifest = source / "pal/plugins_builtin/sqlite_vec_l3/plugin.toml"
    expected["version"] = tomllib.loads(manifest.read_text())["version"]
    assert record.pop("updated_at") > 0
    assert expected == record


def test_hook_process_receipts(build, tmp_path):
    source = tmp_path / "source"
    module = source / "pal/plugins_builtin/example"
    module.mkdir(parents=True)
    runner = source / "pal/packages/hook_runner.py"
    runner.parent.mkdir()
    runner.write_bytes((_installed_source() / "pal/packages/hook_runner.py").read_bytes())
    (module / "plugin.toml").write_text(
        'plugin_id="example"\nversion="1"\n[installation]\nprotocol="pal.install.v1"\nentrypoint="example_hook"\n'
    )
    (source / "example_hook.py").write_text(dedent("""
        from pathlib import Path
        import os
        import time

        def check(context):
            root = Path(context["runtime_root"])
            assert os.getsid(0) == os.getpid()
            assert Path("context.json").is_file()
            (root / "workspace").write_text(str(Path.cwd()))
            (root / "started").write_text(str(os.getpid()))
            if root.name in ("cancel", "timeout"):
                time.sleep(30)
            if root.name == "no-receipt":
                os._exit(0)
            if root.name == "signal":
                os.kill(os.getpid(), 15)
            if root.name == "exception":
                raise RuntimeError("hook check raised")
            return {"ok": False, "reason": "missing dependency"}
    """))
    for mode in ("cancel", "timeout", "exception", "negative", "no-receipt", "signal"):
        root = tmp_path / mode
        result = _run_hook(build, root, source, "example", mode)
        assert result["ticks"] > 0
        assert not Path((root / "workspace").read_text()).exists()
        with pytest.raises(ProcessLookupError):
            os.kill(int((root / "started").read_text()), 0)
        record, = result["items"]
        assert record["status"] == "failed" and record["stage"] == "check"
        assert "prepare_result" not in record
        assert result["error"] == record["error"]
        if mode in ("cancel", "timeout"):
            assert result["system"] == (errno.ECANCELED if mode == "cancel" else errno.ETIMEDOUT)
        elif mode == "no-receipt":
            assert result["system"] == errno.ENOENT
        elif mode == "signal":
            assert "signal 15" in result["error"]
        else:
            assert "exit 1" in result["error"]
            assert ("hook check raised" if mode == "exception" else "missing dependency") in result["error"]


def test_installed_prepare_survives_lock_contention(build, tmp_path):
    command = [build / "native_package_job_driver", "contention", tmp_path, sys.executable,
               _installed_source(), "sqlite_vec_l3"]
    job = json.loads(subprocess.check_output(command, text=True, timeout=30))
    record = json.loads((tmp_path / "packages/records/builtin-sqlite_vec_l3.json").read_text())
    assert job["status"] == "ready" and job["notification"] == "queued"
    assert record["verify_result"]["sqlite_vec_version"]
    assert job["result"] == record
    assert job == json.loads((tmp_path / "packages/jobs" / f"{job['job_id']}.json").read_text())


def test_completion_observation_matches_legacy(build, legacy_root):
    script = dedent("""
        import json, sys
        sys.path.insert(0, sys.argv[1])
        import asyncio
        from unittest.mock import Mock
        from pal.packages.notifications import PackageCompletionSource
        context, host = Mock(), Mock()
        context.port_registry.observe.return_value.current = host
        context.port_registry.observe.return_value.optional = host
        host.turn_execution_options.return_value = dict(core_mode="normal", max_output_tokens=1024)
        host.start_background_turn.return_value = None
        source = PackageCompletionSource(context)
        job = "a" * 32
        state = {"status": "ready", "started_at": 2.5, "finished_at": 4.75, "operation": "install",
                 "job_id": job, "result": {"id": "demo", "activation": "installed_inactive"}}
        state.update(notification="pending", notification_error="private", next_step="private")
        source.notifier("original")(state)
        notice, = source.drain(context)
        asyncio.run(source.handle(notice, context))
        continuation = host.start_background_turn.call_args.args[0]
        event = continuation.opening_event
        message = event.payload
        assert message.message_id == event.event_id
        print(json.dumps({"id": message.message_id, "text": message.text, "kind": message.semantic_kind,
                          "origin": message.metadata["opening_turn_id"]}))
    """)
    expected = subprocess.check_output([sys.executable, "-I", "-c", script, str(legacy_root / "src")],
                                       text=True, timeout=20)
    actual = subprocess.check_output([build / "native_package_job_driver", "notice"], text=True, timeout=15)
    assert json.loads(actual) == json.loads(expected)
