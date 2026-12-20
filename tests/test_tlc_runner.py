"""Fail closed on incomplete inventory and false-positive TLC outcomes."""
import json
from pathlib import Path

import pytest

from scripts.run_tlc import SUCCESS, accepted, ensure_jar, load_inventory


@pytest.mark.parametrize("kind", ["negative", "witness"])
@pytest.mark.parametrize("initial", [False, True])
def test_counterexamples_require_exact_invariant_and_clean_exit(kind, initial):
    case = {"kind": kind, "invariant": "Ownership"}
    output = "Error: Invariant Ownership is violated.\nError: The behavior up to this point is:\nFinished in 1s\n"
    if initial:
        output = "Error: Invariant Ownership is violated by the initial state:\ns = 0\nFinished in 1s\n"
    assert accepted(case, 12, output)
    for status in (0, 1, 13, 137, None):
        assert not accepted(case, status, output)
    assert not accepted(case, 12, output.replace("Ownership", "AnotherInvariant"))
    assert not accepted(case, 12, output + "Error: TLC threw an unexpected exception.\n")
    assert not accepted(case, 12, output.replace("Finished in 1s", ""))


def test_positive_models_must_complete_without_errors():
    case = {"kind": "positive"}
    complete = SUCCESS + "\n1 states generated, 1 distinct states found, 0 states left on queue.\nFinished in 1s\n"
    assert accepted(case, 0, complete)
    assert not accepted(case, 0, SUCCESS)
    assert not accepted(case, 0, complete.replace("1 distinct", "0 distinct"))
    assert not accepted(case, 0, complete.replace("0 states left", "1 states left"))
    assert not accepted(case, 0, complete.replace("Finished in 1s", ""))
    assert not accepted(case, 0, "Parsing file Example.tla")
    assert not accepted(case, 0, complete + "\nError: failure")
    assert not accepted(case, None, SUCCESS)
    assert not accepted({"kind": "retired"}, 0, SUCCESS)


def test_inventory_rejects_new_configs_and_unchecked_modules(tmp_path):
    folder = tmp_path / "spec/core"
    folder.mkdir(parents=True)
    (folder / "Example.cfg").write_text("INIT Init\nNEXT Next\n")
    (folder / "Example.tla").write_text("---- MODULE Example ----\n====\n")
    case = {"config": "spec/core/Example.cfg", "module": "spec/core/Example.tla", "kind": "positive"}
    manifest = tmp_path / "spec/tlc-suite.json"
    manifest.write_text(json.dumps({"cases": [case]}))
    assert load_inventory(tmp_path)["cases"] == [case]
    (folder / "Forgotten.cfg").write_text("INIT Init\nNEXT Next\n")
    with pytest.raises(ValueError, match="Unclassified TLC configs"):
        load_inventory(tmp_path)
    (folder / "Forgotten.cfg").unlink()
    (folder / "Forgotten.tla").write_text("---- MODULE Forgotten ----\n====\n")
    with pytest.raises(ValueError, match="Unclassified/missing TLA modules"):
        load_inventory(tmp_path)
    (folder / "Forgotten.tla").unlink()
    manifest.write_text(json.dumps({"cases": [case, case]}))
    with pytest.raises(ValueError, match="Duplicate"):
        load_inventory(tmp_path)
    manifest.write_text(json.dumps({"cases": [{**case, "kind": "negative", "invariant": "Ownership"}]}))
    with pytest.raises(ValueError, match="explicit INVARIANT declaration"):
        load_inventory(tmp_path)
    (folder / "Example.cfg").write_text("INIT Init\nNEXT Next\nINVARIANTS TypeOK Ownership\n")
    assert load_inventory(tmp_path)["cases"][0]["invariant"] == "Ownership"


def test_missing_or_changed_tool_is_an_error_not_a_skip(tmp_path):
    jar = tmp_path / "tla2tools.jar"
    pin = {"sha256": "0" * 64}
    with pytest.raises(ValueError, match="missing"):
        ensure_jar(jar, pin)
    jar.write_bytes(b"different tool")
    with pytest.raises(ValueError, match="mismatch"):
        ensure_jar(jar, pin)
    assert jar.read_bytes() == b"different tool"


def test_repository_inventory_is_complete():
    load_inventory()


def test_download_is_verified_before_installing_jar(tmp_path, monkeypatch):
    import hashlib
    import io
    import urllib.request

    jar = tmp_path / "tools/tla2tools.jar"
    payload = b"pinned test tool bytes"
    pin = {"url": "https://example.invalid/tla2tools.jar", "sha256": hashlib.sha256(payload).hexdigest()}
    monkeypatch.setattr(urllib.request, "urlopen", lambda *args, **kwargs: io.BytesIO(b"wrong bytes"))
    with pytest.raises(ValueError, match="pinned SHA-256"):
        ensure_jar(jar, pin, download=True)
    assert not jar.exists()
    monkeypatch.setattr(urllib.request, "urlopen", lambda *args, **kwargs: io.BytesIO(payload))
    ensure_jar(jar, pin, download=True)
    assert jar.read_bytes() == payload


def test_java_standard_module_extraction_is_private_to_each_case(tmp_path, monkeypatch):
    from subprocess import CompletedProcess

    from scripts import run_tlc

    monkeypatch.setattr(run_tlc, "ROOT", tmp_path)
    folder = tmp_path / "spec/core"
    folder.mkdir(parents=True)
    (folder / "Example.tla").write_text("---- MODULE Example ----\n====\n")
    directories = []

    def fake_java(command, *, stdout, **kwargs):
        directory = Path(command[command.index("-metadir") + 1])
        assert directory.is_dir()
        assert f"-Djava.io.tmpdir={directory}" in command[:command.index("-jar")]
        directories.append(directory)
        stdout.write(SUCCESS + "\n1 states generated, 1 distinct states found, 0 states left on queue.\nFinished in 1s\n")
        return CompletedProcess(command, 0)

    monkeypatch.setattr(run_tlc.subprocess, "run", fake_java)
    for name in ("First", "Second"):
        config = f"spec/core/{name}.cfg"
        (tmp_path / config).write_text("INIT Init\nNEXT Next\n")
        case = {"config": config, "module": "spec/core/Example.tla", "kind": "positive"}
        result = run_tlc.run_case(case, jar=tmp_path / "tlc.jar", out=tmp_path, timeout=1, heap="1g", workers=1)
        assert result["status"] == "passed"
    assert len(set(directories)) == 2
    assert all(not directory.exists() for directory in directories)


def test_native_tlc_inventory_requires_success_even_when_mutant_uses_same_config(tmp_path):
    from scripts.run_native_tlc import FILE_EMITTERS, coverage

    spec = tmp_path / "spec"
    out = tmp_path / "reports"
    spec.mkdir()
    out.mkdir()
    for suite in FILE_EMITTERS:
        (out / f"file-{suite}.log").touch()
    (spec / "Receipt.cfg").touch()
    report = {"kind": "mutant", "passed": True, "exit_code": 12,
              "expected_invariant": "ReceiptBound", "observed_invariant": "ReceiptBound",
              "config": "Receipt.cfg"}
    (out / "report.json").write_text(json.dumps(report))
    with pytest.raises(ValueError, match="Missing .*Receipt.cfg"):
        coverage(spec, out)

    positive = out / "positive"
    positive.mkdir()
    (positive / "report.json").write_text(json.dumps(
        {"kind": "safety", "passed": True, "exit_code": 0, "config": "Receipt.cfg"}
    ))
    assert coverage(spec, out)["configs"] == ["Receipt.cfg"]
    report["observed_invariant"] = "Unrelated"
    (out / "report.json").write_text(json.dumps(report))
    with pytest.raises(ValueError, match="Unexpected verdict"):
        coverage(spec, out)


def test_native_tlc_file_counterexample_cannot_count_as_success(tmp_path):
    from scripts.run_native_tlc import FILE_EMITTERS, coverage

    for suite in FILE_EMITTERS:
        (tmp_path / f"file-{suite}.log").touch()
    (tmp_path / "FileCommitUnsafe.cfg").touch()
    log = tmp_path / "file-commit.log"
    log.write_text("FileCommitUnsafe verified\n")
    with pytest.raises(ValueError, match="Unexpected file model verdict"):
        coverage(tmp_path, tmp_path)
    log.write_text("FileCommitUnsafe expected counterexample\n")
    assert coverage(tmp_path, tmp_path)["configs"] == ["FileCommitUnsafe.cfg"]


def test_native_tlc_includes_each_package_and_dialogue_mode_in_its_own_directory(tmp_path):
    from scripts.run_native_tlc import extra_checks

    commands = extra_checks(tmp_path / "jacquard", "c++", tmp_path / "tools.jar", tmp_path)
    assert {(cmd[1].name, cmd[-1]) for cmd in commands.values()} == {
        ("check_package_job.py", "--switch"),
        ("check_package_job.py", "--removal"),
        ("check_dialogue.py", "--compact-proposal-only"),
        ("check_dialogue.py", "--tool-batch-only"),
    }
    for name, command in commands.items():
        assert command[command.index("--output") + 1] == tmp_path / name
        assert name not in {"package_job", "dialogue"}


def test_native_tlc_suites_do_not_share_java_extraction_paths(tmp_path):
    import shlex

    from scripts.run_native_tlc import suite_environment

    original = {"JAVA_TOOL_OPTIONS": "-ea"}
    for name in ("package switch", "package removal"):
        scratch = tmp_path / name
        child = suite_environment(original, scratch)
        assert scratch.is_dir()
        assert shlex.split(child["JAVA_TOOL_OPTIONS"]) == ["-ea", f"-Djava.io.tmpdir={scratch.resolve()}"]
    assert original == {"JAVA_TOOL_OPTIONS": "-ea"}


def test_native_tlc_overlapping_coverage_cannot_hide_an_empty_suite(tmp_path):
    from scripts.run_native_tlc import FILE_EMITTERS, coverage

    spec = tmp_path / "spec"
    spec.mkdir()
    (spec / "Reset.cfg").touch()
    (spec / "FileCommit.cfg").touch()
    for suite in FILE_EMITTERS:
        (tmp_path / f"file-{suite}.log").touch()
    (tmp_path / "file-commit.log").write_text("FileCommit verified\n")
    nested = tmp_path / "resident_journal/reset_commit"
    nested.mkdir(parents=True)
    report = json.dumps({"kind": "safety", "passed": True, "exit_code": 0, "config": "Reset.cfg"})
    (nested / "report.json").write_text(report)
    required = ("file-commit", "resident_journal", "reset_commit")
    with pytest.raises(ValueError, match="No native model verdicts for .*reset_commit"):
        coverage(spec, tmp_path, required=required)
    standalone = tmp_path / "reset_commit"
    standalone.mkdir()
    (standalone / "report.json").write_text(report)
    assert coverage(spec, tmp_path, required=required)["reports"]["safety"] == 2
    with pytest.raises(ValueError, match="No native model verdicts for .*file-cancel"):
        coverage(spec, tmp_path, required=(*required, "file-cancel"))
