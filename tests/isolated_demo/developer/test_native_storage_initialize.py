"""Fresh, offline native storage publication and independent legacy compatibility."""
from contextlib import closing
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys

import pytest

from tests.isolated_demo.developer.test_native_endpoint_inspect import app, invoke as list_endpoints
from tests.isolated_demo.developer.test_native_endpoint_insert import declaration, invoke as add_endpoint
from tests.isolated_demo.developer.test_native_bundle_deployment import compact_gate, provider, _run


def command(root):
    args = [str(app()), "init-storage", "--runtime-root", str(root)]
    if os.environ.get("PAL_NATIVE_STORAGE_INIT_MEMCHECK") == "1":
        args = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *args]
    return args


def invoke(root):
    result = subprocess.run(command(root), capture_output=True, text=True,
                            env=dict(os.environ, PYTHONPATH="/not-a-python-runtime"), timeout=30)
    assert result.returncode != 99, result.stderr
    return result


def profiles(root):
    with closing(sqlite3.connect(root / "pal.sqlite3")) as db:
        persona = db.execute("SELECT persona_id,display_name,language,vibe,tone,core_policy,created_at,updated_at FROM pal_personas").fetchone()
        prefs = db.execute("SELECT preference_id,style_preference,timezone,preferences_blob,created_at,updated_at FROM user_preferences").fetchone()
        assert persona[-2] == persona[-1] and prefs[-2] == prefs[-1]
        assert db.execute("SELECT count(*) FROM llm_endpoints").fetchone() == (0,)
        assert db.execute("SELECT count(*) FROM pal_runtime_settings").fetchone() == (0,)
        assert db.execute("SELECT count(*) FROM channel_endpoints").fetchone() == (0,)
        assert db.execute("PRAGMA integrity_check").fetchone() == ("ok",)
        return persona[:-3] + (json.loads(persona[-3]),), prefs[:-3] + (json.loads(prefs[-3]),)


def test_published_storage_is_a_complete_legacy_readable_database(tmp_path):
    root = tmp_path / "native"
    root.mkdir(mode=0o700)
    result = invoke(root)
    assert result.returncode == 0, result.stderr
    actual = profiles(root)
    assert actual[0][1] == "Pal"
    assert actual[1][2] == "Asia/Shanghai"
    assert (root / "pal.sqlite3").stat().st_mode & 0o777 == 0o600
    assert sorted(entry.name for entry in root.iterdir()) == ["packages", "pal.sqlite3"]
    assert json.loads(list_endpoints(root, "--json").stdout) == {"active_endpoint_id": None, "items": []}
    observed = (root / "pal.sqlite3").read_bytes()
    refusal = invoke(root)
    assert refusal.returncode == 2
    assert '"stage":"not_pristine"' in refusal.stderr
    assert (root / "pal.sqlite3").read_bytes() == observed

    oracle = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not oracle:
        pytest.skip("pinned independent legacy checkout not supplied")
    legacy = Path(oracle).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    prior = tmp_path / "legacy"
    prior.mkdir(mode=0o700)
    check = subprocess.run([sys.executable, "-c", """
from pathlib import Path
import sqlite3, sys
from pal.foundation.persistence import PalV2Database
from pal.identity.models import PalPersonaModel, UserPreferencesModel
from pal.channel.models import ChannelEndpointModel
from pal.identity.repository import IdentityRepository
from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
from pal.llm.schema import assert_llm_endpoint_schema_current
path = Path(sys.argv[1])
db = PalV2Database(path)
db.initialize((PalPersonaModel, UserPreferencesModel, LLMEndpointModel, PalRuntimeSettingModel, ChannelEndpointModel))
try:
    IdentityRepository().ensure_defaults()
finally:
    db.close()
with sqlite3.connect(sys.argv[2]) as native:
    assert_llm_endpoint_schema_current(native)
""", str(prior / "pal.sqlite3"), str(root / "pal.sqlite3")],
        cwd=legacy, env=dict(os.environ, PYTHONPATH=str(legacy / "src")),
        text=True, capture_output=True, timeout=15)
    assert check.returncode == 0, check.stderr
    assert actual == profiles(prior)


@pytest.mark.parametrize("case", ["database", "database_symlink", "data", "secrets", "staging", "packages", "marker",
                                  "malformed_config", "config_symlink", "nonprivate", "lease"])
def test_initialize_refuses_nonpristine_or_unavailable_root(tmp_path, case):
    from pal.packages.process import runtime_lease
    root = tmp_path / "runtime"
    root.mkdir(mode=0o700)
    sentinel = None
    if case in {"database", "secrets", "marker"}:
        sentinel = root / {"database": "pal.sqlite3", "secrets": "secrets.json", "marker": "endpoint-id-migration.json"}[case]
        sentinel.write_bytes(b"existing state sentinel")
    elif case in {"database_symlink", "config_symlink"}:
        target = tmp_path / "target"
        target.write_bytes(b"existing state sentinel")
        sentinel = target
        (root / ("pal.sqlite3" if case == "database_symlink" else "config.toml")).symlink_to(target)
    elif case in {"data", "staging", "packages"}:
        directory = root / {"data": "data", "staging": ".native-storage-initializing", "packages": "packages"}[case]
        directory.mkdir()
        sentinel = directory / "existing"
        sentinel.write_bytes(b"existing state sentinel")
    elif case == "malformed_config":
        (root / "config.toml").write_text("[malformed")
    elif case == "nonprivate":
        root.chmod(0o755)
    if case == "lease":
        with runtime_lease(root):
            result = invoke(root)
    else:
        result = invoke(root)
    assert result.returncode == 2 and result.stdout == "", result
    if sentinel:
        assert sentinel.read_bytes() == b"existing state sentinel"
    if case not in {"database", "database_symlink"}:
        assert not (root / "pal.sqlite3").exists()
    if case != "staging":
        assert not (root / ".native-storage-initializing").exists()
    with runtime_lease(root):
        pass


def test_concurrent_initialization_never_replaces_the_winner(tmp_path):
    root = tmp_path / "native"
    root.mkdir(mode=0o700)
    processes = [subprocess.Popen(command(root), stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) for _ in range(2)]
    receipts = [process.communicate(timeout=30) for process in processes]
    assert sorted(process.returncode for process in processes) == [0, 2], receipts
    assert profiles(root)[0][1] == "Pal"
    assert not (root / ".native-storage-initializing").exists()


def test_fresh_native_storage_actual_bundle_roundtrip(tmp_path, provider):
    root = tmp_path / "native"
    root.mkdir(mode=0o700)
    (root / "config.toml").write_text("[budget]\ncontext_margin_min=16\nfallback_max_output_tokens=64\n[llm]\nrequest_timeout_seconds=3\n")
    original = (root / "config.toml").read_bytes()
    initialized = invoke(root)
    assert initialized.returncode == 0, initialized.stderr
    assert (root / "config.toml").read_bytes() == original
    empty = _run(app(), root, "/quit\n")
    assert [event["event"] for event in empty] == ["ready", "closed"], empty
    url, requests = provider
    inserted = add_endpoint(root, data=json.dumps({**declaration(), "base_url": url, "credential_ref": "PAL_SYNTHETIC_HOST_KEY"}))
    assert inserted.returncode == 0, inserted.stderr
    first = _run(app(), root, "/model fixture-new off\n/confirm\nfirst question\n/quit\n")
    assert [event["event"] for event in first] == ["ready", "advice", "selected", "reply", "closed"], first
    assert first[3]["text"] == "answer 1" and first[3]["checkpoint"] == 1
    resumed = _run(app(), root, "second question\n/quit\n")
    assert resumed[0]["restored"] and resumed[0]["checkpoint"] == 1
    assert resumed[1]["text"] == "answer 2" and resumed[1]["checkpoint"] == 2
    assert len(requests) == 2


def test_initialization_io_failure_does_not_publish_partial_database(tmp_path):
    import resource

    root = tmp_path / "native"
    root.mkdir(mode=0o700)

    def file_limit():
        resource.setrlimit(resource.RLIMIT_FSIZE, (4096, 4096))

    # The CLI must surface the SQLite failure without a visible database.
    # Ignore SIGXFSZ in the subprocess so EFBIG reaches the SQLite writer.
    result = subprocess.run(command(root),
                            capture_output=True, text=True, restore_signals=False,
                            preexec_fn=file_limit, timeout=10)
    assert result.returncode == 2 and result.stdout == "", result
    lines = [line.removeprefix("pal-native init-storage: ") for line in result.stderr.splitlines()
             if line.startswith("pal-native init-storage: ")]
    assert len(lines) == 1, result.stderr
    diagnostic = json.loads(lines[0])
    assert diagnostic["extent"] == 0 and diagnostic["stage"] in {"schema", "schema_commit"}
    assert not (root / "pal.sqlite3").exists()
    from pal.packages.process import runtime_lease
    with runtime_lease(root):
        pass
