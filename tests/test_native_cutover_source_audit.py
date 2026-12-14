"""Source inventory cannot turn an incomplete native bundle into release proof."""
from __future__ import annotations

import json
from pathlib import Path
import subprocess

from scripts import check_native_resident_cutover as audit


def _fixture(tmp_path: Path, monkeypatch, source: str, *, entry: str = "pal.main:main") -> Path:
    path = tmp_path / "python/pal/bootstrap/example.py"
    path.parent.mkdir(parents=True)
    path.write_text(source, encoding="utf-8")
    (tmp_path / "pyproject.toml").write_text(
        f'[project.scripts]\npal = "{entry}"\n', encoding="utf-8"
    )
    monkeypatch.setattr(audit, "PROBES", (
        audit.Probe("2", "python/pal/bootstrap/example.py", "compose_runtime",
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
    assert result["unreadable"] == ["python/pal/bootstrap/example.py"]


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
    probes = tuple(probe for probe in audit.PROBES if probe.path == "python/pal/main.py")
    _fixture(tmp_path, monkeypatch, "")
    monkeypatch.setattr(audit, "PROBES", probes)
    (tmp_path / "python/pal/main.py").write_text("""\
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
    runner = tmp_path / "python/pal/bunshin/runner_components/runtime_build.py"
    runner.parent.mkdir(parents=True)
    runner.write_text("def build_role_llm(): return LLMRuntime()")
    result = audit.audit_sources(tmp_path)
    assert [item.path for item in result.blockers] == ["python/pal/bunshin/runner_components/runtime_build.py"]


def test_role_broker_fixtures_cannot_ship_again(tmp_path, monkeypatch):
    _fixture(tmp_path, monkeypatch, "def compose_runtime(): pass")
    fixtures = Path(__file__).parent / "legacy_host/role"
    names = {p.name for p in fixtures.glob("*.py") if p.name != "__init__.py"}
    assert {"llm_proxy.py", "native_role_model_data.py", "semantic_request_policy.py"} <= names
    target = tmp_path / "python/pal/bunshin"
    target.mkdir()
    for name in names:
        (target / name).touch()
    assert {item.path for item in audit.audit_sources(tmp_path).blockers} == {
        f"python/pal/bunshin/{name}" for name in names
    }


def test_retired_mixed_host_cannot_reappear_unnoticed(tmp_path, monkeypatch):
    _fixture(tmp_path, monkeypatch, "def compose_runtime(): pass")
    paths = ["python/pal/bootstrap/service.py", "python/pal/runtime_app.py", "python/pal/core/native_host.py",
             "python/pal/core/prompt_compiler.py", "python/pal/core/compaction_operation.py",
             "python/pal/core/runtime.py", "python/pal/core/turn_executor.py",
             "python/pal/llm/commands.py", "python/pal/llm/control.py", "python/pal/llm/control_presentation.py",
             "python/pal/core/native_profile.py", "python/pal/core/native_effects.py",
             "python/pal/core/native_bridge.py", "python/pal/core/native_control_transactions.py"]
    for name in paths:
        path = tmp_path / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text("# Even a renamed constructor needs review.")
    assert sorted(item.path for item in audit.audit_sources(tmp_path).blockers) == sorted(paths)


def test_production_tree_cannot_host_another_python_resident():
    import ast

    source = Path(__file__).resolve().parents[1] / "python" / "pal"
    violations = []
    retired = {"MinimalOperatingRulesPromptFragmentProvider", "agent_turn_program", "channel_turn_program", "background_observation_program",
               "CoreScheduler", "reduce_scheduling", "CoreRuntimeState", "AgentTurnRuntimeState", "CompactionGate",
               "PalCore", "TurnExecutor", "AgentTurnRuntime", "LLMControl",
               "PalRuntimeApp", "build_runtime_app", "legacy_runtime_app", "legacy_host",
               "NativeCoreHost", "StubRuntimeHandle", "RuntimeComposer", "open_runtime"}
    for path in source.rglob("*.py"):
        text = path.read_text(encoding="utf-8")
        if not any(token in text for token in retired):
            continue
        for node in ast.walk(ast.parse(text)):
            if isinstance(node, (ast.ClassDef, ast.FunctionDef, ast.AsyncFunctionDef)):
                if node.name in retired:
                    violations.append((path, node.lineno))
            if isinstance(node, (ast.Import, ast.ImportFrom)):
                names = [alias.name for alias in node.names]
                if isinstance(node, ast.ImportFrom):
                    names.append(node.module or "")
                if any(retired.intersection(name.split("."))
                       for name in names):
                    violations.append((path, node.lineno))
    assert not violations


def test_tools_manifest_and_scoring_import_no_business_owner():
    import sys

    source = Path(__file__).resolve().parents[1] / "python"
    script = """
import sys
sys.path.insert(0, sys.argv[1])
from pal.eval_tools import DEFAULT_TOOLS_BENCHMARK, load_tools_benchmark, _build_report
manifest, cases = load_tools_benchmark(DEFAULT_TOOLS_BENCHMARK)
assert cases
_build_report(manifest=manifest, manifest_path=DEFAULT_TOOLS_BENCHMARK,
              generation_hash="empty", tool_contracts=[], runs=[])
forbidden = {"pal.bootstrap.service", "pal.runtime_app", "pal.core.native_host",
             "pal.core.runtime", "tests.legacy_host.runtime", "tests.legacy_host.turn_executor", "pal.llm.runtime", "pal.llm.transport", "tests.legacy_runtime_app"}
assert not forbidden.intersection(sys.modules), sorted(forbidden.intersection(sys.modules))
"""
    subprocess.run([sys.executable, "-I", "-c", script, str(source)], check=True, timeout=30)


def test_resident_without_installed_eval_command_is_incomplete(tmp_path, monkeypatch, capsys):
    _fixture(tmp_path, monkeypatch, "def compose_runtime(): pass")
    artifact = tmp_path / "pal-native"
    artifact.write_text("private fixture")
    monkeypatch.setattr(audit.subprocess, "run", lambda argv, **kwargs:
                        subprocess.CompletedProcess(argv, 0, "pal-native run --runtime-root <dir>", ""))
    assert audit.main(["--root", str(tmp_path), "--native-binary", str(artifact), "--json"]) == 1
    result = json.loads(capsys.readouterr().out)
    assert result["artifact"]["resident_run_advertised"]
    assert not result["artifact"]["tools_eval_advertised"] and not result["release_ready"]


def test_pending_request_contract_loads_without_resident_state():
    import sys

    source = Path(__file__).resolve().parents[1] / "python"
    script = """
import sys
sys.path.insert(0, sys.argv[1])
from pal.core import contracts
assert contracts.PendingControlRequest.__module__ == "pal.core.contracts"
for name in ("CoreRuntimeState", "CoreSnapshot", "ControlScopeState", "AgentTurnRuntimeState"):
    assert not hasattr(contracts, name), name
forbidden = {"pal.core.turn_state", "pal.core.compaction_coordinator", "tests.legacy_host"}
assert not forbidden.intersection(sys.modules), sorted(forbidden.intersection(sys.modules))
"""
    subprocess.run([sys.executable, "-I", "-c", script, str(source)], check=True, timeout=30)


def test_wheel_rejects_historical_host_and_role_modules_without_importing_them():
    stale = {"pal/bunshin/llm_proxy.py", "pal/core/turn_executor.py", "pal/llm/control.py",
             "pal/bootstrap/service.py", "tests/legacy_host/role/semantic_metadata.py"}
    current = {"pal/llm/capabilities.py", "pal/bunshin/role_root.py", "pal/core/scheduling.py"}
    assert audit.retired_wheel_members(stale | current) == stale
