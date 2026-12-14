"""The frozen C++ corpus surface: select_fixture and fixture_input.

The probe is compiled from the owned source with the experiment's warning flags
and driven as a native driver drives it: resolve one selection, then read the
indexed ingress envelopes. Every ingress value is compared byte for byte.
"""

from __future__ import annotations

import shutil
import subprocess
from pathlib import Path

import pytest

import corpus_support as support

SELECTIONS = support.SELECTIONS


def _ingress_rows(script: str, wire: str) -> list[tuple[str, str, str]]:
    return [
        (record["message_id"], record["text"], record["binding"])
        for record in support.stream_records(script, wire, "ingress")
    ]


def test_owned_source_compiles_warning_free(tmp_path) -> None:
    compiler = shutil.which("g++")
    if compiler is None:
        pytest.skip("no C++ compiler available")
    object_file = tmp_path / "fixture_corpus.o"
    result = subprocess.run(
        [
            compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-Wpedantic",
            f"-I{support.NATIVE_INCLUDE}", "-c",
            str(support.REPO_ROOT / "src/corpus/fixture_corpus.cpp"), "-o", str(object_file),
        ],
        capture_output=True, text=True,
    )
    assert result.returncode == 0, result.stderr
    assert object_file.is_file()


@pytest.mark.parametrize(("script", "wire"), SELECTIONS)
def test_selection_resolves_to_the_content_addressed_slice(script: str, wire: str, run_probe) -> None:
    result = run_probe("select", script, wire)
    assert result.returncode == 0, result.stderr
    path, sha256 = result.stdout.rstrip("\n").split("\t")
    committed = support.package_path(script, wire)
    assert Path(path) == committed
    assert sha256 == support.digest_of(committed)
    assert sha256 in committed.name


@pytest.mark.parametrize(("script", "wire"), SELECTIONS)
def test_indexed_ingress_matches_the_python_records(script: str, wire: str, run_probe) -> None:
    result = run_probe("enumerate", script, wire)
    assert result.returncode == 0, result.stderr
    assert result.stdout.splitlines()[-1] == "end"
    assert support.parse_ingress_output(result.stdout) == _ingress_rows(script, wire)


def test_ingress_enumeration_is_stateless_and_repeatable(run_probe) -> None:
    result = run_probe("enumerate_twice", "priority_and_barriers", "anthropic_messages")
    assert result.returncode == 0, result.stderr
    first, second = result.stdout.split("--\n")
    rows = support.parse_ingress_output(first)
    assert rows == support.parse_ingress_output(second)
    assert len(rows) == 2


def test_index_past_the_end_is_nullopt_and_not_an_error(run_probe) -> None:
    rows = _ingress_rows("long_history", "openai_completion")
    for index in (len(rows) - 1, len(rows), len(rows) + 7):
        result = run_probe("index", "long_history", "openai_completion", index)
        assert result.returncode == 0, result.stderr
        if index == len(rows) - 1:
            assert result.stdout.startswith("present\t")
        else:
            assert result.stdout == "nullopt\n"


def test_resolution_needs_no_configuration_and_env_wins(tmp_path, run_probe) -> None:
    """The fixture packages/ default resolves the shared slice; the env root overrides it."""
    unset = run_probe("select", "ordinary", "openai_completion", root=None)
    assert unset.returncode == 0, unset.stderr
    assert unset.stdout.split("\t")[0] == str(support.package_path("ordinary", "openai_completion"))

    source = support.package_path("ordinary", "openai_completion")
    digest = support.digest_of(source)
    (tmp_path / f"ordinary.openai_completion.{digest}.palcorpus").write_bytes(source.read_bytes())
    override = run_probe("select", "ordinary", "openai_completion", root=tmp_path)
    assert override.returncode == 0, override.stderr
    assert override.stdout.split("\t")[0] == str(tmp_path / source.name)


def test_missing_slice_fails_before_any_input(tmp_path, run_probe) -> None:
    result = run_probe("select", "ordinary", "openai_completion", root=tmp_path)
    assert result.returncode == 1
    assert "missing corpus slice" in result.stderr
    assert result.stdout == ""


def test_missing_packages_root_is_diagnostic(tmp_path, run_probe) -> None:
    result = run_probe("select", "ordinary", "openai_completion", root=tmp_path / "absent")
    assert result.returncode == 1
    assert "fixture packages directory is missing" in result.stderr


def test_digest_mismatch_fails_before_any_input(tmp_path, run_probe) -> None:
    source = support.package_path("ordinary", "openai_completion")
    (tmp_path / f"ordinary.openai_completion.{'1' * 64}.palcorpus").write_bytes(source.read_bytes())
    result = run_probe("enumerate", "ordinary", "openai_completion", root=tmp_path)
    assert result.returncode == 1
    assert "does not match expected" in result.stderr
    assert result.stdout == ""


def test_ambiguous_slice_is_diagnostic(tmp_path, run_probe) -> None:
    source = support.package_path("ordinary", "openai_completion").read_bytes()
    digest = support.digest_bytes(source)
    (tmp_path / f"ordinary.openai_completion.{digest}.palcorpus").write_bytes(source)
    (tmp_path / f"ordinary.openai_completion.{'2' * 64}.palcorpus").write_bytes(source)
    result = run_probe("select", "ordinary", "openai_completion", root=tmp_path)
    assert result.returncode == 1
    assert "ambiguous corpus slice" in result.stderr


def test_selection_header_mismatch_is_diagnostic(tmp_path, run_probe) -> None:
    source = support.package_path("restart", "openai_completion")
    digest = support.digest_of(source)
    (tmp_path / f"ordinary.openai_completion.{digest}.palcorpus").write_bytes(source.read_bytes())
    result = run_probe("enumerate", "ordinary", "openai_completion", root=tmp_path)
    assert result.returncode == 1
    assert "header does not match the selection" in result.stderr
    assert "end" not in result.stdout


def _ordinary_records():
    _, stored = support.parse_package(support.package_path("ordinary", "openai_completion"))
    return stored


def _malformed_ingress_slices() -> dict[str, bytes]:
    source = support.package_path("ordinary", "openai_completion").read_bytes()
    lines = source.split(b"\n")
    duplicate = b'ingress\t{"message_id":"msg:1","text":"again","binding":"binding:9"}'
    mutated = _ordinary_records()
    first = next(index for index, (tag, _) in enumerate(mutated) if tag == "ingress")
    mutated[first] = ("ingress", {**mutated[first][1], "text": "   "})
    return {
        "shape": source.replace(b'{"message_id":"msg:1"', b'{"message_id":1', 1),
        "blank": support.encode_package("ordinary", "openai_completion", mutated),
        "duplicate": b"\n".join(lines[:2] + [duplicate] + lines[2:]),
        "unterminated": source[:-1],
    }


def test_malformed_ingress_is_never_reported_as_end(tmp_path, run_probe) -> None:
    for name, data in _malformed_ingress_slices().items():
        digest = support.digest_bytes(data)
        (tmp_path / f"ordinary.openai_completion.{digest}.palcorpus").write_bytes(data)
        result = run_probe("enumerate", "ordinary", "openai_completion", root=tmp_path)
        assert result.returncode == 1, f"{name}: {result.stdout!r} {result.stderr!r}"
        assert "end" not in result.stdout, name
        assert result.stderr.startswith("error: "), name


def test_escaped_and_unicode_ingress_agrees_between_readers(tmp_path, run_probe, corpus) -> None:
    """The hand-written C++ string reader must decode exactly like the Python reader."""
    texts = [
        'quote " and backslash \\ survive',
        "tab\tnewline\ncarriage\r",
        "accents: caf\u00e9 na\u00efve \u4f60\u597d",
        "astral: \U0001f600 \U0001f680",
        "path\\/slash",
    ]
    records: list[tuple[str, dict]] = [
        ("ingress", {"message_id": f"msg:{index + 1}", "text": text, "binding": f"binding:{index + 1}"})
        for index, text in enumerate(texts)
    ]
    records.append(("tool_schemas", {"name": "note_read", "description": "", "input_schema": {"type": "object"}}))
    records.append((
        "provider_frames",
        {"incarnation": 1, "request": 1, "frame": 1,
         "payload": {"kind": "json", "value": {"choices": []}}, "last": True},
    ))
    path, digest = support.write_package(tmp_path, "ordinary", "anthropic_messages", records)
    expected = [(f"msg:{index + 1}", text, f"binding:{index + 1}") for index, text in enumerate(texts)]

    view = corpus.open_fixture(path, "ordinary", "anthropic_messages", digest)
    try:
        published = [(record["message_id"], record["text"], record["binding"]) for record in view.records("ingress")]
    finally:
        view.close()
    assert published == expected

    result = run_probe("enumerate", "ordinary", "anthropic_messages", root=tmp_path)
    assert result.returncode == 0, result.stderr
    assert support.parse_ingress_output(result.stdout) == expected
