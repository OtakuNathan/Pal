"""Historical v2/v3 broker harness used only by protocol regressions."""
from __future__ import annotations

import asyncio
import contextlib
import os
from collections.abc import AsyncGenerator, Mapping
from pathlib import Path
from typing import Any

from pal.bunshin.ipc import BUNSHIN_RUNTIME_DB_PATH_ENV, LLM_SEMANTIC_STREAM_METHOD, LLM_TRANSPORT_STREAM_METHOD
from tests.legacy_host.role.llm_admission import authorize_role_request
from pal.bunshin.manager import BunshinManager
from tests.legacy_host.role.llm_replay_authority import NativeCheckpointReplayObserver, portable_checkpoint_replays
from pal.llm.native_usage import NativeUsageLedger
from tests.legacy_role_semantic import NativeSemanticBroker
from tests.legacy_role_wire import LLMProxy, serve_llm_stream


class LegacyBrokerManager(BunshinManager):
    native_semantic_broker: NativeSemanticBroker | None = None

    @staticmethod
    def _load_role_guards() -> Any:
        from pal.core.native_backend import load_native_extension

        return load_native_extension()

    def __post_init__(self) -> None:
        self.checkpoint_replays = portable_checkpoint_replays
        if self.native_model_service:
            from pal.core.native_backend import load_native_extension
            self.checkpoint_replays = NativeCheckpointReplayObserver(load_native_extension())
        super().__post_init__()
        if self.native_model_service:
            configured_db = str(os.environ.get(BUNSHIN_RUNTIME_DB_PATH_ENV) or "").strip()
            database_path = self.runtime_db_path or (Path(configured_db) if configured_db else self.runtime_root / "pal.sqlite3")
            broker = NativeSemanticBroker.from_runtime_root(self.runtime_root, database_path=database_path)
            self.native_semantic_broker = broker
            self.llm_proxy = LLMProxy(self.runtime_root, usage=broker.usage)
        else:
            self.llm_proxy = LLMProxy(self.runtime_root)

    async def _serve_llm_stream_request(
        self,
        request: dict[str, Any],
        reader: asyncio.StreamReader,
        writer: asyncio.StreamWriter,
        *,
        worker: bool,
    ) -> None:
        async def open_stream() -> AsyncGenerator[dict[str, Any], None]:
            method = request.get("method")
            if method not in {LLM_TRANSPORT_STREAM_METHOD, LLM_SEMANTIC_STREAM_METHOD}:
                raise ValueError(f"sidecar method is not streamable: {method}")
            params = dict(request.get("params") or {})
            if worker:
                params = await self._authorize_worker_broker_params(params)
            if method == LLM_SEMANTIC_STREAM_METHOD:
                if self.native_semantic_broker is None:
                    raise ValueError("native semantic LLM broker is not configured")
                return self.llm_semantic_stream_updates(params)
            if self.native_semantic_broker is not None:
                raise ValueError("encoded provider wire is not admitted by the semantic LLM broker")
            return self.llm_transport_stream_frames(params)

        await serve_llm_stream(
            reader, writer, open_stream, request_id=str(request.get("id") or ""),
            error_kind="role_gateway" if worker else "manager", logger=self.logger,
        )

    async def llm_semantic_stream_updates(self, params: dict[str, Any]) -> AsyncGenerator[dict[str, Any], None]:
        state = self._require_broker_run(params)
        broker = self.native_semantic_broker
        if broker is None:
            raise ValueError("native semantic LLM broker is not configured")
        accepted = broker.authorize(state.pack.metadata, params,
            run_id=state.run_id, attempt_id=state.attempt_id)
        broker.retain_scopes({broker.identity_policy.scope(row.run_id, row.attempt_id)
                             for row in self.runs.values() if row.active and row.attempt_id})
        scope = accepted.request.logical_scope_id
        if not broker.has_seeded_scope(scope):
            messages = self.checkpoint_replays(self.runtime_root, state.bunshin_id, state.pack.metadata, attempt_id=state.attempt_id)
            broker.seed_scope(scope, messages)
        async with contextlib.aclosing(broker.stream(accepted)) as stream:
            async for update in stream:
                yield update

    async def llm_transport_stream_frames(self, params: dict[str, Any]) -> AsyncGenerator[dict[str, Any], None]:
        state = self._require_broker_run(params)
        if self.native_semantic_broker is not None:
            raise ValueError("encoded provider wire is not admitted by the semantic LLM broker")
        endpoint, request = authorize_role_request(state.pack.metadata, params)
        async with contextlib.aclosing(self.llm_proxy.stream(state.run_id, state.attempt_id, endpoint, request)) as stream:
            async for frame in stream:
                yield frame

    async def llm_usage_receipt(self, params: dict[str, Any]) -> dict[str, Any]:
        state = self._require_broker_run(params)
        if self.native_semantic_broker is not None:
            raise ValueError("semantic attempt usage is Manager-owned")
        return self.llm_proxy.record_usage(state.run_id, state.attempt_id, params)

    async def refresh_llm_endpoints(self, _params: Mapping[str, Any] | None = None) -> dict[str, Any]:
        if self.native_semantic_broker is not None:
            result = self.native_semantic_broker.refresh_endpoints()
            return {"ok": True, "runtime_loaded": True, "refreshed": True, **result}
        refreshed = await self.llm_proxy.retire_transport()
        return {"ok": True, "runtime_loaded": False, "refreshed": refreshed}

    def _unregister_broker_run(self, run_id: str, process_group_reaped: bool) -> None:
        super()._unregister_broker_run(run_id, process_group_reaped)
        broker = self.native_semantic_broker
        if broker is not None:
            broker.retain_scopes({broker.identity_policy.scope(row.run_id, row.attempt_id)
                for row in self.runs.values() if row.active and row.attempt_id and row.run_id != run_id})

    async def _close_all(self) -> None:
        await super()._close_all()
        if self.native_semantic_broker is not None:
            await self.native_semantic_broker.aclose()
            if isinstance(self.native_semantic_broker.usage, NativeUsageLedger):
                self.llm_proxy.retain_terminal_usage(self.native_semantic_broker.terminal_usage_snapshot())
            self.native_semantic_broker = None
        await self.llm_proxy.retire_transport()
