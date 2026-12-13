"""Compare the job owner with an independently installed legacy operation stub."""
import json
import subprocess
import sys
from pathlib import Path
from textwrap import dedent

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
    source = subprocess.check_output(
        [sys.executable, "-I", "-c", "from pal.plugins.paths import _source_plugins_root; print(_source_plugins_root())"],
        text=True, timeout=15,
    ).strip()
    assert Path(source).is_absolute()
    native = subprocess.check_output([build / "native_package_job_driver", "prepare", source], text=True, timeout=15)
    expected, actual = json.loads(legacy), json.loads(native)
    assert expected.pop("updated_at") > 0 and actual.pop("updated_at") > 0
    assert actual == expected
