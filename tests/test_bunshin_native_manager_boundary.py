"""The shipping Manager coordinates native children without a second model service."""
from __future__ import annotations

import asyncio
from io import BytesIO
from pathlib import Path
import subprocess
import sys
from unittest.mock import AsyncMock, Mock

import pytest

from pal.bunshin.capabilities import BunshinManagerProvider
from pal.bunshin.manager import BunshinManager
from tests.test_native_live_bridge import native_module  # noqa: F401
from pal.foundation.sidecar import read_sidecar_message_sync


@pytest.mark.parametrize("native", [False, True])
def test_cold_manager_never_imports_a_second_model_runtime(tmp_path, request, native):
    extension = Path(request.getfixturevalue("native_module").__file__).parent if native else None
    code = """
import asyncio, sys
from pathlib import Path
sys.path.insert(0, sys.argv[1])
from pal.bunshin.manager_main import BunshinManager
if sys.argv[3]:
    sys.path.insert(0, sys.argv[3])
manager = BunshinManager(Path(sys.argv[2]), native_model_service=bool(sys.argv[3]))
try:
    assert manager.health()["llm_model_service"] == "native_role_v1"
    assert asyncio.run(manager.refresh_llm_endpoints()) == {"ok": True, "runtime_loaded": False, "refreshed": False}
finally:
    asyncio.run(manager.close_all())
forbidden = {"pal.llm.runtime", "pal.llm.endpoint", "pal.llm.transport", "pal.bootstrap.service",
             "pal.bunshin.llm_semantic_proxy", "pal.bunshin.llm_transport", "tests.legacy_broker_manager"}
assert not forbidden.intersection(sys.modules), sorted(forbidden.intersection(sys.modules))
"""
    subprocess.run([sys.executable, "-I", "-c", code, str(Path(__file__).resolve().parents[1] / "src"), str(tmp_path), str(extension or "")],
                   timeout=30, check=True)


@pytest.mark.parametrize("worker", [False, True])
@pytest.mark.parametrize("method", ["llm_transport_stream_v2", "llm_semantic_stream_v3"])
def test_retired_stream_finishes_once_without_provider_submission(tmp_path, method, worker):
    async def scenario():
        manager = BunshinManager(tmp_path)
        writer = Mock(drain=AsyncMock())
        try:
            await manager._serve_llm_stream_request(
                {"method": method, "id": "old", "params": {"sensitive": "private-data"}},
                asyncio.StreamReader(), writer, worker=worker,
            )
            writer.write.assert_called_once()
            writer.drain.assert_awaited_once()
            frame = read_sidecar_message_sync(BytesIO(writer.write.call_args.args[0]))
            assert frame["id"] == "old" and frame["type"] == "stream_end" and frame["ok"] is False
            assert frame["error"]["kind"] == "unsupported" and frame["error"]["provider_started"] is False
            assert "private-data" not in str(frame)
        finally:
            await manager.close_all()

    asyncio.run(scenario())

@pytest.mark.parametrize("service, checks", [("native_semantic_v3", True), ("native_role_v1", False),
                                               ("native_role_v1", "true")])
def test_attached_manager_rechecks_native_service(tmp_path, service, checks):
    provider = BunshinManagerProvider(tmp_path, native_model_service=True)
    health = {"ok": True, "health_source": "bunshin_manager", "lifecycle_protocol": "plugin_raii.v1",
              "llm_model_service": service, "native_memory_checks": checks}
    with pytest.raises(RuntimeError, match="native role service"):
        provider._validate_service(health)
    assert provider._validate_health(health) == health  # old managers can still drain


def test_private_web_facade_has_no_resident_or_general_execution_runtime(tmp_path):
    code = """
import asyncio, sys
from pathlib import Path
sys.path.insert(0, sys.argv[1])
from pal.bunshin.host_web_runtime import build_host_web_runtime
bundle = build_host_web_runtime(Path(sys.argv[2]))
try:
    assert set(bundle._routes) == {"search_web", "read_browser_page"}
    forbidden = {"pal.core.runtime", "pal.core.main_context", "pal.core.module_lifecycle",
                 "pal.execution.runtime", "pal.llm.runtime", "pal.bootstrap.service"}
    assert not forbidden.intersection(sys.modules), sorted(forbidden.intersection(sys.modules))
finally:
    asyncio.run(bundle.close())
"""
    subprocess.run([sys.executable, "-I", "-c", code, str(Path(__file__).resolve().parents[1] / "src"),
                    str(tmp_path)], timeout=30, check=True)
