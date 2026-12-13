"""Cold admission must distinguish a good preview from a deployable catalogue."""
from pathlib import Path
import sqlite3
import subprocess
import sys

import pytest

from scripts.check_native_catalogue import enabled_declarations
from tests.isolated_demo.developer.test_native_bundle_deployment import DECLARATION, _seed
from tests.isolated_demo.developer.test_native_endpoint_inspect import app


@pytest.mark.parametrize("binding,expected,preview", [
    (DECLARATION, 0, 1),
    ({}, 1, 1),
    ({"native_model": {**DECLARATION["native_model"], "assembly": "unregistered_assembly"}}, 1, 0),
])
def test_wizard_preview_never_changes_persisted_admission(tmp_path, binding, expected, preview):
    path = _seed(tmp_path, "https://example.invalid/v1", binding)
    before = path.read_bytes()
    assert enabled_declarations(tmp_path)[0]["credential_ref"] != "PAL_SYNTHETIC_HOST_KEY"
    result = subprocess.run([
        sys.executable, str(Path(__file__).resolve().parents[3] / "scripts/check_native_catalogue.py"),
        "--native-binary", app(), "--runtime-root", tmp_path, "--preview-wizard", "--rehearse-first-binding",
    ], capture_output=True, text=True, timeout=45)
    assert result.returncode == expected, result.stderr
    assert f"PERSISTED BINDINGS {1 - expected}/1" in result.stdout
    assert f"WIZARD PREVIEW {preview}/1" in result.stdout
    assert ("FIRST BINDING not required" if binding else "FIRST BINDING 1/1") in result.stdout
    assert "PAL_SYNTHETIC_HOST_KEY" not in result.stdout + result.stderr
    assert path.read_bytes() == before


def test_empty_catalogue_cannot_pass(tmp_path):
    with sqlite3.connect(_seed(tmp_path, "https://example.invalid/v1")) as db:
        db.execute("UPDATE llm_endpoints SET enabled=0")
    with pytest.raises(ValueError, match="No enabled endpoints"):
        enabled_declarations(tmp_path)
