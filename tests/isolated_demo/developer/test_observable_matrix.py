import json
import subprocess
import sys

import pytest

from experiments.native_core.demo import check_observable as matrix


@pytest.mark.parametrize(("code", "output", "expected"), [
    (0, "observable projection: MATCH", 0),
    (1, "observable projection: DIFFERENCE", 1),
    (1, "", 2),
    (0, "observable projection: DIFFERENCE", 2),
    (-11, "", 2),
])
def test_projection_requires_a_consistent_verdict(tmp_path, monkeypatch, capsys, code, output, expected):
    monkeypatch.setattr(matrix, "CASES", (("ordinary", "openai_completion"),))
    monkeypatch.setattr(sys, "argv", ["check", "--demo", "demo", "--output", str(tmp_path)])
    diagnostic = "evidence: missing header" if not output else ""
    runs = iter([
        subprocess.CompletedProcess([], 1, f"report: {tmp_path}/run/report/report.txt", ""),
        subprocess.CompletedProcess([], code, output, diagnostic),
    ])
    monkeypatch.setattr(subprocess, "run", lambda *args, **kwargs: next(runs))
    assert matrix.main() == expected
    row, = json.loads((tmp_path / "observable-summary.json").read_text())
    assert row["err"] == diagnostic
    if expected == 2:
        assert "INVALID EVIDENCE" in capsys.readouterr().out
