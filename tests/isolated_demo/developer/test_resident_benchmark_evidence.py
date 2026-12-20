"""Verify rejection paths for evidence gathered from the private resident."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

import pytest

from scripts.native.live.benchmark_runtime import check_requests, mapped_images, verify_images


def test_installed_benchmark_uses_current_execution_and_memory_contracts():
    installed = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    legacy = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not installed or not legacy or not sys.platform.startswith("linux"):
        pytest.skip("requires the installed Linux bundle and frozen Python checkout")
    prefix = Path(installed).absolute()
    script = Path(__file__).resolve().parents[3] / "scripts/native/live/benchmark_runtime.py"
    with TemporaryDirectory(dir="/tmp") as home:
        result = subprocess.run(
            [prefix / "bin/python", script, "--no-builtins", "--memory-tools", "--workload", "read-file",
             "--messages", "1"],
            cwd=home, timeout=120, capture_output=True, text=True,
            env={"HOME": home, "TMPDIR": home, "PATH": os.environ.get("PATH", os.defpath),
                 "PAL_NATIVE_CATALOGUE_LEGACY_ROOT": str(Path(legacy).absolute()),
                 "PYTHONDONTWRITEBYTECODE": "1", "PYTHONPATH": str(prefix / "lib/pal-native")},
        )
        assert result.returncode == 0, result.stderr
        previous, current = json.loads(result.stdout)
        assert (previous["backend"], current["backend"]) == ("python", "native")
        assert str((prefix / "bin/pal-native").resolve()) in current["loaded_images"]
        for row in (previous, current):
            assert len(row["history_turns"]) == 2 and len(row["provider_requests"]) == 4
            assert row["read_receipt_differences"] == ["effect", "first read next_tool_hints"]


def test_mapping_hash_requires_the_same_file(tmp_path, monkeypatch):
    binary = tmp_path / "a directory" / "pal-native"
    binary.parent.mkdir()
    binary.write_bytes(b"first")
    stat = binary.stat()
    device = f"{os.major(stat.st_dev):x}:{os.minor(stat.st_dev):x}"
    row = f"0010-0020 r-xp 0000 {device} {stat.st_ino} {binary}\n"
    monkeypatch.setattr(Path, "read_text", lambda path: row)
    assert mapped_images(1) == {str(binary): hashlib.sha256(b"first").hexdigest()}
    binary.rename(binary.with_name("old"))
    binary.write_bytes(b"second")
    with pytest.raises(RuntimeError, match="replaced"):
        mapped_images(1)


def test_standalone_and_tool_image_boundaries(tmp_path):
    binary = tmp_path / "bin/pal-native"
    library = tmp_path / "lib/pal-native"
    images = {str(binary): "digest"}
    for name in ("libpal_native_model_host.so.169", "libpal_native_ir.so.36",
                 "pal_model_openai_completion.so", "pal_model_default_assembly.so", "pal_model_common_strategies.so"):
        images[str(library / name)] = "digest"
    verify_images(images, binary, False)
    verify_images(images, binary, True)
    for tools, path, reason in (
        (False, "libpython3.13.so", "Unexpected Python"),
        (True, "libpython3.13.so", "Unexpected Python"),
        (True, "lib/pal-native/libpal_native_python_channel_image.so", "Unexpected Python"),
        (True, "_pal_native_resident.cpython-313.so", "Transitional"),
        (True, "pal_model_openai_completion.so", "foreign library"),
        (True, "lib/pal-native/libpal_native_ir.so.37", "exactly one"),
    ):
        with pytest.raises(AssertionError, match=reason):
            verify_images({**images, str(tmp_path / path): "digest"}, binary, tools)


def test_request_evidence_requires_tool_mounts_and_a_stable_surface():
    rows = [{"aliases": ["read_file", "write_file", "edit_file", "run_shell"]}] * 4
    check_requests(rows, "native", 1, "read-file", True, False)
    with pytest.raises(AssertionError, match="memory tools"):
        check_requests(rows, "native", 1, "read-file", True, True)
    with pytest.raises(AssertionError, match="made 3 requests"):
        check_requests(rows[:-1], "native", 1, "read-file", True, False)
    with pytest.raises(AssertionError, match="changed"):
        check_requests([*rows[:-1], {"aliases": []}], "native", 1, "read-file", True, False)


def test_read_receipt_differences_are_limited_to_the_pinned_hosts_and_first_hint():
    from scripts.native.live.benchmark_runtime import _READ_HINTS, check_read_result

    body = "     1\tPAL_PRIVATE_READ_OK"
    unchanged = "File unchanged; this line range is already available in the current context."
    footer = "\n\nTool result metadata: " + json.dumps({"next_tool_hints": _READ_HINTS}, separators=(",", ":"))
    assert [hint["name"] for hint in _READ_HINTS] == ["edit_file", "write_file"]
    previous = dict(kind="tool_result", name="read_file", status="ok", ok=True, call_id="read_1",
                    content=body, effect="applied")
    first = dict(previous, content=body + footer, effect="none")
    second = dict(first, content=unchanged, call_id="read_2")
    check_read_result(previous, "python", 1)
    check_read_result(first, "native", 1)
    check_read_result(second, "native", 2)
    for invalid in (previous, dict(first, effect="applied"), dict(first, content=body),
                    dict(first, content=body.replace("READ", "WRITE") + footer), dict(first, status="error"),
                    dict(first, content=body + footer.replace("edit_file", "run_shell")),
                    dict(first, ok=1), dict(first, call_id="read_2")):
        with pytest.raises(AssertionError):
            check_read_result(invalid, "native", 1)
    with pytest.raises(AssertionError):
        check_read_result(dict(second, content=unchanged + footer), "native", 2)
    with pytest.raises(AssertionError):
        check_read_result(first, "python", 1)


def test_memcheck_evidence_requires_complete_unsuppressed_totals():
    from scripts.native.live.benchmark_runtime import memcheck_summary

    raw = """==15== LEAK SUMMARY:
==15==    definitely lost: 240 bytes in 3 blocks
==15==    indirectly lost: 0 bytes in 0 blocks
==15==      possibly lost: 1,104 bytes in 1 blocks
==15==    still reachable: 1,084,031 bytes in 840 blocks
==15==         suppressed: 0 bytes in 0 blocks
==15== ERROR SUMMARY: 4 errors from 4 contexts (suppressed: 0 from 0)
"""
    assert memcheck_summary(raw) == {
        "definitely lost": 240, "indirectly lost": 0, "possibly lost": 1104, "still reachable": 1084031,
        "suppressed": 0, "errors": 4, "suppressed_errors": 0,
    }
    for invalid in (raw + raw, raw.partition("ERROR SUMMARY")[0], raw.replace("possibly lost", "truncated")):
        with pytest.raises(ValueError):
            memcheck_summary(invalid)
    freed = """==35== All heap blocks were freed -- no leaks are possible
==35== ERROR SUMMARY: 0 errors from 0 contexts (suppressed: 1 from 1)
"""
    assert memcheck_summary(freed)["suppressed_errors"] == 1


def test_resident_memcheck_rejects_missing_or_unrelated_descriptor_reports():
    from scripts.native.live.benchmark_runtime import memcheck_summary

    fd = "==25== FILE DESCRIPTORS: 3 open (3 std) at exit.\n"
    heap = """==25== All heap blocks were freed -- no leaks are possible
==25== ERROR SUMMARY: 0 errors from 0 contexts (suppressed: 0 from 0)
"""
    assert memcheck_summary(fd + heap, track_fds=True)["nonstandard_fds"] == 0
    assert memcheck_summary(fd.replace("3 open", "5 open") + heap, track_fds=True)["nonstandard_fds"] == 2
    for invalid in ("", fd + fd, fd.replace("25", "26"), fd.replace("3 std", "2 std"), fd.replace("3 open", "2 open")):
        with pytest.raises(ValueError):
            memcheck_summary(invalid + heap, track_fds=True)


def test_extension_loss_comparison_preserves_stack_identity_and_multiplicity():
    from scripts.native.live.benchmark_runtime import extension_losses

    image = "/installed package/_pydantic_core.so"
    raw = f"""==10== 80 bytes in 1 blocks are definitely lost in loss record 1 of 3
==10==    at 0x484BDD0: realloc (vg_replace_malloc.c:1801)
==10==    by 0x5C2F358: ??? (in {image})
==10==    by 0x5C2E033: ??? (in {image})
==10==    by 0x59728F: PyModule_ExecDef (in /usr/bin/python3.13)
"""
    losses = extension_losses(raw * 2, image)
    relocated = raw.replace("0x5C2", "0x6C2")
    assert losses.total() == 2
    assert (losses & extension_losses(relocated, image)).total() == 1
    for other in (raw.replace("80 bytes", "81 bytes"), raw.replace("definitely", "possibly"),
                  raw.replace("E033", "E034"), raw.replace("realloc", "malloc"),
                  raw.replace(image, "/foreign/_pydantic_core.so"),
                  raw.replace(image, "/pal-native", 1)):
        assert not (losses & extension_losses(other, image))
