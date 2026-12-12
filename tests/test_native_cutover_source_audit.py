"""Source inventory cannot turn an incomplete native bundle into release proof."""
from __future__ import annotations

import json
from pathlib import Path
import subprocess

from scripts import check_native_resident_cutover as audit


def _fixture(tmp_path: Path, monkeypatch, source: str, *, entry: str = "pal.main:main") -> Path:
    path = tmp_path / "src/pal/bootstrap/service.py"
    path.parent.mkdir(parents=True)
    path.write_text(source, encoding="utf-8")
    (tmp_path / "pyproject.toml").write_text(
        f'[project.scripts]\npal = "{entry}"\n', encoding="utf-8"
    )
    monkeypatch.setattr(audit, "PROBES", (
        audit.Probe("2", "src/pal/bootstrap/service.py", "compose_runtime",
                    ("LLMRuntime",), "Model service owns generation"),
    ))
    return path


def test_audit_matches_real_owner_call_not_strings_or_other_scope(tmp_path, monkeypatch):
    _fixture(tmp_path, monkeypatch, '''\
from pal.llm.runtime import LLMRuntime as OldModel
def independent_legacy():
    return LLMRuntime()
def compose_runtime():
    # LLMRuntime()
    evidence = "LLMRuntime()"
    return OldModel()
''')
    result = audit.audit_sources(tmp_path)
    assert result.entry == "pal.main:main"
    assert not result.unreadable and not result.retired_or_changed_probes
    assert [(item.owner, item.symbol, item.line) for item in result.blockers] == [
        ("compose_runtime", "LLMRuntime", 7),
    ]


def test_alias_in_other_scope_is_not_an_owner_call(tmp_path, monkeypatch, capsys):
    _fixture(tmp_path, monkeypatch, '''\
def independent_legacy():
    from pal.llm.runtime import LLMRuntime as OldModel
    return OldModel()
def compose_runtime():
    return NativeOwner()
''')
    assert audit.main(["--root", str(tmp_path), "--json"]) == 0
    result = json.loads(capsys.readouterr().out)
    assert result["source_gate"] == "no_known_blockers"
    assert not result["release_ready"] and result["remaining_acceptance"]


def test_disappearing_probe_cannot_be_certified(tmp_path, monkeypatch, capsys):
    _fixture(tmp_path, monkeypatch, "def replacement():\n    return NativeOwner()\n")
    assert audit.main(["--root", str(tmp_path), "--json"]) == 2
    result = json.loads(capsys.readouterr().out)
    assert result["source_gate"] == "inconclusive"
    assert result["retired_or_changed_probes"] and not result["release_ready"]


def test_unreadable_source_refuses(tmp_path, monkeypatch, capsys):
    _fixture(tmp_path, monkeypatch, "def invalid(")
    assert audit.main(["--root", str(tmp_path), "--json"]) == 1
    result = json.loads(capsys.readouterr().out)
    assert result["source_gate"] == "refused"
    assert result["unreadable"] == ["src/pal/bootstrap/service.py"]


def test_standalone_dialogue_help_does_not_prove_production_run(tmp_path, monkeypatch, capsys):
    _fixture(tmp_path, monkeypatch, "def compose_runtime():\n    return NativeOwner()\n")
    artifact = tmp_path / "pal-native"
    artifact.write_text("test fixture")
    calls = []

    def run(argv, **kwargs):
        calls.append(argv)
        return subprocess.CompletedProcess(argv, 0, "Usage: pal-native dialogue --runtime-root <dir>\n"
                                           "       pal-native check-config --runtime-root <dir>\n", "")

    monkeypatch.setattr(audit.subprocess, "run", run)
    assert audit.main(["--root", str(tmp_path), "--native-binary", str(artifact), "--json"]) == 1
    result = json.loads(capsys.readouterr().out)
    assert calls == [[str(artifact.resolve()), "--help"]]
    assert result["artifact"]["commands"] == ["check-config", "dialogue"]
    assert not result["artifact"]["resident_run_advertised"] and not result["release_ready"]


def test_changed_entry_requires_new_probe_review(tmp_path, monkeypatch, capsys):
    _fixture(tmp_path, monkeypatch, "def compose_runtime():\n    return NativeOwner()\n", entry="pal.native:launch")
    assert audit.main(["--root", str(tmp_path), "--json"]) == 2
    result = json.loads(capsys.readouterr().out)
    assert result["source_gate"] == "inconclusive" and not result["release_ready"]


def test_public_cli_probe_detects_reintroduced_owner_in_renamed_helper(tmp_path, monkeypatch):
    probes = tuple(probe for probe in audit.PROBES if probe.path == "src/pal/main.py")
    _fixture(tmp_path, monkeypatch, "")
    monkeypatch.setattr(audit, "PROBES", probes)
    (tmp_path / "src/pal/main.py").write_text("""\
def main():
    return _launch_run()
def _launch_run():
    return renamed_helper()
def renamed_helper():
    from pal.runtime_app import build_runtime_app as legacy
    return legacy()
""")
    result = audit.audit_sources(tmp_path)
    assert not result.retired_or_changed_probes
    assert [(item.owner, item.symbol) for item in result.blockers] == [("renamed_helper", "build_runtime_app")]


def test_retired_role_composition_cannot_reappear_unnoticed(tmp_path, monkeypatch):
    _fixture(tmp_path, monkeypatch, "def compose_runtime(): pass")
    runner = tmp_path / "src/pal/bunshin/runner_components/runtime_build.py"
    runner.parent.mkdir(parents=True)
    runner.write_text("def build_role_llm(): return LLMRuntime()")
    result = audit.audit_sources(tmp_path)
    assert [item.path for item in result.blockers] == ["src/pal/bunshin/runner_components/runtime_build.py"]
