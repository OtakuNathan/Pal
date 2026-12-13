"""Memory observations through the installed private resident and real tool calls."""
import fcntl
import json
import sqlite3

from tests.native_service_fixture import installed_services
from tests.test_native_plugin_management import plugin_inspector  # noqa: F401


def test_memory_observation_respects_reader_lease_and_current_turn(plugin_inspector):
    root, url, invoke, _ = plugin_inspector

    def observe():
        return json.loads(invoke("inspect_memory_state").removeprefix("Memory hub:\n"))

    with installed_services(root, url, memory=True):
        first = observe()
        assert first["l1_count"] == 1 and first["l2_count"] == 0
        assert first["active_provider"]["counts"]["fact_count"] == 2
        assert first["active_provider"]["read_only"] is False
        generation = root / "memory/generations/initial"
        with (generation / "readers.lock").open("rb") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            partial = observe()
            assert partial["l1_count"] == 2 and partial["active_provider"] is None
            assert partial["diagnostics"]["partial"]
            assert "active_provider" in partial["diagnostics"]["unavailable_sections"]
        restored = observe()
        assert restored["l1_count"] == 3 and restored["active_provider"] == first["active_provider"]
        with sqlite3.connect(root / "memory/archive.sqlite3") as conn:
            conn.execute("UPDATE generation_bindings SET profile_json=? WHERE generation_id='initial'",
                         (json.dumps({"model_name": "mismatch"}),))
        assert observe()["active_provider"]["read_only"] is True


def test_memory_observation_without_bound_provider(plugin_inspector):
    root, url, invoke, _ = plugin_inspector
    with installed_services(root, url, "checklist"):
        result = json.loads(invoke("inspect_memory_state").removeprefix("Memory hub:\n"))
        assert result["active_provider"] is None and result["active_l3_provider"] is None
        assert result["available_l3_providers"] == []
        assert result["l1_count"] == 1
        assert "invalid_arguments" in invoke("inspect_memory_state", bogus=True)
        assert not (root / "memory/archive.sqlite3").exists()
