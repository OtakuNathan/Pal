"""A checked SDK can emit more diagnostics than a pipe holds during a turn."""

import os
import sys
import tempfile
import time

from tests.native_service_fixture import InstalledService


def test_installed_service_preserves_busy_stderr_and_consecutive_receipts(tmp_path):
    emit = (
        "import sys\n"
        "sys.stderr.write('x' * (2**20) + 'first\\nsecond\\n')\n"
        "sys.stderr.flush()\n"
        "print('done', flush=True)\n"
    )
    with tempfile.TemporaryFile() as log:
        with InstalledService([sys.executable, "-I", "-c", emit], env=os.environ, cwd=tmp_path, log=log) as proc:
            try:
                deadline = time.monotonic() + 10
                proc.wait_diagnostic("first", deadline=deadline)
                proc.wait_diagnostic("second", deadline=deadline)
                out, _ = proc.communicate(timeout=10)
                assert proc.returncode == 0 and out == "done\n"
            finally:
                if proc.poll() is None:
                    proc.kill()
        log.seek(0)
        assert log.read() == b"x" * (2**20) + b"first\nsecond\n"
