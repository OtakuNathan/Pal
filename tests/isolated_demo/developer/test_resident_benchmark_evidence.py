"""Verify rejection paths for evidence gathered from the private resident."""
import hashlib
import os
from pathlib import Path

import pytest

from experiments.native_core.live.benchmark_runtime import check_requests, mapped_images, verify_images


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
    for name in ("libpal_native_model_host.so.167", "libpal_native_ir.so.36",
                 "pal_model_openai_completion.so", "pal_model_default_assembly.so", "pal_model_common_strategies.so"):
        images[str(library / name)] = "digest"
    verify_images(images, binary, False)
    with pytest.raises(AssertionError, match="Missing loopback"):
        verify_images(images, binary, True)
    images[str(library / "libpal_native_python_channel_image.so")] = "digest"
    verify_images(images, binary, True)
    for tools, path, reason in (
        (False, "libpython3.13.so", "Unexpected Python"),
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
