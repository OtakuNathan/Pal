"""The artifact module's tools on the native tool facet: a loop for their coroutines, a scope, and custody for an import."""
from __future__ import annotations

from tests import native_facet_calls as fixture_calls
import json
from pathlib import Path

import pytest

from pal.execution import native_tool_facet as facet
from pal.foundation import PalV2Database
from pal.foundation.persistence import database_proxy
from tests.test_native_artifact_read_repository import native_module  # noqa: F401


ARTIFACT_ALIASES = ["import_artifact", "inspect_artifact_info", "inspect_artifact_state", "search_artifacts"]
BEGIN_TURN, SEAL_BATCH, INTERRUPT_TURN, END_TURN = 1, 2, 3, 4
COMMIT, ABORT, ACKNOWLEDGE = 1, 2, 3


def _root(path: Path) -> Path:
    """A runtime root whose only declared provider is the artifact module's; it makes its own tables."""
    path.mkdir(parents=True, exist_ok=True)
    (path / "config").mkdir()
    (path / "config" / "native_tool_providers.json").write_text(
        json.dumps({"modules": ["pal.plugins_builtin.artifact.native_tools"]}), encoding="utf-8",
    )
    return path


def _sample(root: Path, name: str, text: str) -> Path:
    path = root / name
    path.write_text(text, encoding="utf-8")
    return path


def _invoke(root: Path, tool: dict, arguments: dict):
    mode = "indirect" if tool["mode"] == "indirect" else "direct"
    return fixture_calls.invoke_tool_facet(
        str(root), ("turn-1", f"call-{tool['alias']}", tool["alias"], tool["canonical"], json.dumps(arguments), mode, 0, 0, 1),
    )


def _session(root: Path):
    return facet._SESSIONS[facet._canonical_root(str(root))]  # noqa: SLF001 - the test reads the session it opened


def test_artifact_tools_run_through_the_facet_session_with_a_loop_a_scope_and_custody(native_module, tmp_path):
    previous = database_proxy.obj
    root = _root(tmp_path / "runtime")
    first, second = _sample(root, "notes.txt", "deployment notes\n"), _sample(root, "later.txt", "a later import\n")
    try:
        assert facet.open_tool_facet(str(root)) == 0
        tools = {tool["alias"]: tool for tool in json.loads(facet.describe_tool_facet(str(root)))["tools"]}
        assert sorted(tools) == ARTIFACT_ALIASES
        assert sorted(name for name, record in facet._SESSIONS[facet._canonical_root(str(root))].search_records.items()) == ARTIFACT_ALIASES
        # Nothing has asked for a loop yet.
        assert _session(root).loop is None

        # Outside a turn the facet is running, a tool has no scope to file under: the legacy host answers the same.
        before = _invoke(root, tools["search_artifacts"], {})
        assert before[1] is False and json.loads(before[4])["reason"] == "artifact_scope_unavailable" and before[11] is None
        assert facet.lifecycle_tool_facet(str(root), BEGIN_TURN, "turn-1") == 0

        imported = _invoke(root, tools["import_artifact"], {"path": str(first)})
        assert imported[0:3] == (True, True, "ok") and imported[5] == "builtin:artifact", imported
        structured = json.loads(imported[4])
        first_id = structured["artifact_id"]
        assert structured["artifact"]["status"] != "failed"
        # The import declared its reference as context, and its write is held under a delivery token until the kernel settles it.
        assert len(imported) == 14 and imported[13][0] == "complete" and len(imported[12]) == 1
        assert imported[12][0][1] == "artifact_import" and imported[12][0][3] == (first_id,)
        assert "Local file imported into the current conversation" in imported[12][0][0]
        assert imported[11] and imported[11].startswith("deliv-")
        # A coroutine handler ran on the session's own loop, on a thread of its own.
        session = _session(root)
        assert session.loop is not None and session.loop_thread is not None and session.loop_thread.is_alive()
        assert session.loop_thread.name == f"facet-loop-{session.scope}"
        assert facet.turn_scope(str(root), "turn-1") == session.scope and facet.turn_scope(str(root), "turn-other") is None

        found = _invoke(root, tools["search_artifacts"], {"query": "notes"})
        assert found[1] is True and [item["artifact_id"] for item in json.loads(found[4])["results"]] == [first_id]
        described = _invoke(root, tools["inspect_artifact_info"], {"artifact_id": first_id})
        assert described[1] is True and json.loads(described[4])["artifact_id"] == first_id
        state = _invoke(root, tools["inspect_artifact_state"], {})
        assert state[1] is True and json.loads(state[4])["inventory"]["record_count"] == 1

        # Commit keeps the delivery until the kernel acknowledges it; nothing of the artifact moves. Then it is settled once.
        assert fixture_calls.settle_tool_delivery_facet(str(root), imported[11], COMMIT) == 0
        assert fixture_calls.settle_tool_delivery_facet(str(root), imported[11], ACKNOWLEDGE) == 0
        assert fixture_calls.settle_tool_delivery_facet(str(root), imported[11], COMMIT) == 1

        again = _invoke(root, tools["import_artifact"], {"path": str(second)})
        assert again[1] is True and again[11] and again[11] != imported[11]
        second_id = json.loads(again[4])["artifact_id"]
        # Abort: the result never entered the conversation, and the artifact leaves with it.
        assert fixture_calls.settle_tool_delivery_facet(str(root), again[11], ABORT) == 0
        left = _invoke(root, tools["search_artifacts"], {})
        assert [item["artifact_id"] for item in json.loads(left[4])["results"]] == [first_id]
        gone = _invoke(root, tools["inspect_artifact_info"], {"artifact_id": second_id})
        # What an aborted delivery leaves is a tombstone, as a retired handler's: named for why it went.
        retired = json.loads(gone[4])
        assert gone[1] is False and retired["reason"] == "artifact_handler_retired" and "tool_delivery_aborted" in retired["error"]
        # What was not started holds nothing: a missing source has no delivery.
        missing = _invoke(root, tools["import_artifact"], {"path": str(root / "nowhere.txt")})
        assert missing[1] is False and missing[11] is None and json.loads(missing[4])["reason"] == "source_not_found"

        # The turn ends and so does the scope it had.
        assert facet.lifecycle_tool_facet(str(root), END_TURN, "turn-1") == 0
        assert facet.turn_scope(str(root), "turn-1") is None
        outside = _invoke(root, tools["search_artifacts"], {})
        assert outside[1] is False and json.loads(outside[4])["reason"] == "artifact_scope_unavailable"
        assert [kind for kind, _turn in session.lifecycle_events] == [BEGIN_TURN, END_TURN]

        loop_thread = session.loop_thread
        assert facet.close_tool_facet(str(root)) == 0
        # The facet never borrows or rebinds the shared ORM connection.
        assert not loop_thread.is_alive() and database_proxy.obj is previous
    finally:
        facet.close_tool_facet(str(root))


def test_a_tool_handler_refuses_a_delivery_that_cannot_be_undone(tmp_path):
    """Custody is both halves or none: a delivery without an abort is a handler error, before anything is held."""
    import asyncio

    from pal.artifact.capabilities import ArtifactIntrospectionProvider
    from pal.artifact.models import ArtifactHotStateModel, ArtifactRecordModel, ArtifactRepresentationModel
    from pal.artifact.repository import ArtifactRepository
    from pal.artifact.service import ArtifactManager
    from pal.execution.capability_compiler import compile_provider_subtree
    from pal.execution.native_tool_facet import FacetDeliveryHandle, FacetToolOutcome
    from pal.execution.tool_registry import compile_registry_generation
    from pal.plugins_builtin import native_tool_support

    root = tmp_path / "runtime"
    root.mkdir()
    database = PalV2Database(root / "pal.sqlite3")
    database.initialize((ArtifactRecordModel, ArtifactRepresentationModel, ArtifactHotStateModel))
    try:
        service = ArtifactManager(runtime_root=root, repository=ArtifactRepository())
        provider = ArtifactIntrospectionProvider(service=service, execution_runtime=type("_Host", (), {"turn_io": type("_IO", (), {"artifact_scope_for_turn": lambda self, turn_id: "scope-1"})()})())
        generation = compile_registry_generation(generation_id=1, mounted_subtrees={
            "artifact": compile_provider_subtree(provider, module_id="artifact", lifecycle_scope="pal.detachable", detachable=True),
        })
        records = {**generation.direct_aliases, **generation.indirect_aliases}
        source = root / "held.txt"
        source.write_text("held\n", encoding="utf-8")
        context = {"turn_id": "turn-1", "call_id": "c-1"}

        half = native_tool_support._facet_handler(records["import_artifact"], generation, lambda result: FacetDeliveryHandle(commit=lambda: True))  # noqa: SLF001
        refused = asyncio.run(half({"path": str(source)}, context))
        assert isinstance(refused, FacetToolOutcome) and refused.ok is False and refused.delivery is None
        assert refused.content == "tool declared a delivery without commit and abort: import_artifact"

        whole = native_tool_support._facet_handler(records["import_artifact"], generation, lambda result: FacetDeliveryHandle(commit=lambda: True, abort=lambda: None))  # noqa: SLF001
        held = asyncio.run(whole({"path": str(source)}, context))
        assert isinstance(held, FacetToolOutcome) and held.ok is True and held.delivery is not None
        # The adapter returns a coroutine directly, with no synchronous loop bridge.
        import inspect
        pending = whole({"path": str(source)}, context)
        assert inspect.iscoroutine(pending)
        assert asyncio.run(pending).ok
    finally:
        database.close()


def test_a_coroutine_action_mounts_only_when_the_provider_says_so_and_a_write_needs_its_custody(native_module, tmp_path):
    from pal.artifact.capabilities import ArtifactIntrospectionProvider
    from pal.artifact.repository import ArtifactRepository
    from pal.artifact.service import ArtifactManager
    from pal.core.module_registry import MODULE_TIER_DETACHABLE
    from pal.execution.native_tool_facet import FacetDeliveryHandle
    from pal.plugins_builtin.native_tool_support import NativeToolMountError, mount_native_tool_provider

    provider = ArtifactIntrospectionProvider(service=ArtifactManager(runtime_root=tmp_path, repository=ArtifactRepository()))
    with pytest.raises(NativeToolMountError, match="asynchronous actions are not mountable: import_artifact"):
        mount_native_tool_provider(lambda *_args: None, provider, module_id="artifact", lifecycle_scope=MODULE_TIER_DETACHABLE, detachable=True)
    with pytest.raises(NativeToolMountError, match="artifact: asynchronous actions are not mountable: import_artifact"):
        mount_native_tool_provider(
            lambda *_args: None, provider, module_id="artifact", lifecycle_scope=MODULE_TIER_DETACHABLE, detachable=True,
            actions=("import_artifact",), custody={"import_artifact": lambda result: None},
        )
    with pytest.raises(NativeToolMountError, match="import_artifact: a non-idempotent local_write needs delivery custody"):
        mount_native_tool_provider(
            lambda *_args: None, provider, module_id="artifact", lifecycle_scope=MODULE_TIER_DETACHABLE, detachable=True,
            actions=("import_artifact",), run_coroutines=True,
        )
    with pytest.raises(NativeToolMountError, match="custody named for actions it does not publish: import_artifact"):
        mount_native_tool_provider(
            lambda *_args: None, provider, module_id="artifact", lifecycle_scope=MODULE_TIER_DETACHABLE, detachable=True,
            actions=("search_artifacts",), run_coroutines=True, custody={"import_artifact": lambda result: None},
        )
    # The reads alone mount with the loop; the import with a custody factory beside them.
    mounted: list[tuple] = []
    session = mount_native_tool_provider(
        lambda descriptor, handler: mounted.append((descriptor, handler)), provider, module_id="artifact",
        lifecycle_scope=MODULE_TIER_DETACHABLE, detachable=True, actions=("search_artifacts",), run_coroutines=True,
    )
    assert [descriptor.alias for descriptor, _handler in mounted] == ["search_artifacts"] and session.close is not None
    session.close()


def test_import_and_abort_are_scoped_to_the_original_database(native_module, tmp_path):
    import sqlite3

    roots = []
    try:
        for name in ("one", "two"):
            root = _root(tmp_path / name)
            assert facet.open_tool_facet(str(root)) == 0
            roots.append(root)
            assert facet.lifecycle_tool_facet(str(root), BEGIN_TURN, "turn-1") == 0
        first, other = roots
        tools = json.loads(facet.describe_tool_facet(str(first)))["tools"]
        tool = next(t for t in tools if t["alias"] == "import_artifact")
        imported = _invoke(first, tool, {"path": str(_sample(first, "notes.txt", "private content"))})
        assert imported[1] and imported[11], imported
        artifact_id = json.loads(imported[4])["artifact_id"]

        def records(path):
            with sqlite3.connect(path / "pal.sqlite3") as db:
                return db.execute("SELECT artifact_id,status FROM artifact_records").fetchall()

        assert records(other) == []
        assert records(first)[0][0] == artifact_id
        assert fixture_calls.settle_tool_delivery_facet(str(first), imported[11], ABORT) == 0
        assert records(first) == [(artifact_id, "retired")]
        assert records(other) == []
    finally:
        for root in reversed(roots):
            facet.lifecycle_tool_facet(str(root), END_TURN, "turn-1")
            facet.close_tool_facet(str(root))


def test_missing_metadata_image_refuses_before_provisioning(tmp_path, monkeypatch):
    from pal.artifact import native_repository

    root = _root(tmp_path / "root")
    monkeypatch.setattr(native_repository, "installed_executable", lambda: tmp_path / "prefix/bin/pal-native")
    native_repository.installed_artifact_factory.cache_clear()
    try:
        assert facet.open_tool_facet(str(root)) == 1
        assert not (root / "pal.sqlite3").exists()
        assert facet._canonical_root(str(root)) not in facet._SESSIONS
    finally:
        native_repository.installed_artifact_factory.cache_clear()
        facet.close_tool_facet(str(root))


def test_telegram_files_reach_the_same_artifact_scope_as_tools(native_module, tmp_path, monkeypatch):
    import asyncio
    import re
    import threading
    from types import SimpleNamespace
    from unittest.mock import AsyncMock
    from pal.channel.native_physical_provider import PhysicalBinding
    from pal.channel.native_physical_queue import NativePhysicalQueue
    from tests.isolated_demo.developer.test_native_telegram_physical import VERSION, _endpoint_row, _seed
    from tests.runtime_channel_providers import load_runtime_channel_provider_module

    root = _root(tmp_path / "runtime")
    _endpoint_row(_seed(root, "http://127.0.0.1:1"))
    module = load_runtime_channel_provider_module("telegram", "native_physical")
    queue = NativePhysicalQueue("telegram-fixture", lambda: None)
    binding = PhysicalBinding(root, "telegram-fixture", "telegram", "telegram", VERSION, "physical-1")
    physical = module.TelegramPhysical(binding, queue.offer)
    endpoint = physical.endpoint
    sources = [("计划.md", "text/markdown", "私有正文".encode()), ("data.bin", "application/octet-stream", b"x\x00\xff")]

    async def run():
        endpoint.start_async = AsyncMock()
        endpoint.stop_async = AsyncMock()
        endpoint._authorized = endpoint._polling_running = True
        bot = SimpleNamespace(send_message=AsyncMock(), set_message_reaction=AsyncMock(), get_file=AsyncMock())
        endpoint.application = SimpleNamespace(bot=bot)
        await physical.start()

        async def send(number, source, *, size=None):
            name, mime, data = source
            item = SimpleNamespace(file_name="../" + name, file_id="private-file", file_size=len(data) if size is None else size,
                                   mime_type=mime)
            bot.get_file.return_value = SimpleNamespace(file_path="https://secret/", file_size=len(data),
                                                        download_as_bytearray=AsyncMock(return_value=bytearray(data)))
            message = SimpleNamespace(chat=SimpleNamespace(id=100), from_user=SimpleNamespace(id=200), message_id=number,
                                      caption="/status" if number == 1 else "", document=item)
            await endpoint._on_update(SimpleNamespace(callback_query=None, effective_message=message), None)
            return queue.take_input()

        try:
            assert await send(3, sources[0], size=module._MAX_FILE_BYTES + 1) is None
            bot.get_file.assert_not_awaited()
            assert await send(4, sources[0], size=1) is None
            assert queue.fence(True) == 0
            assert await send(5, sources[0]) is None
            assert queue.fence(False) == 0
            entered, release = threading.Event(), threading.Event()
            receive = facet.channel_artifact_receiver(str(root))

            def delayed(*args):
                entered.set()
                assert release.wait(3)
                return receive(*args)

            with monkeypatch.context() as patch:
                patch.setattr(module, "channel_artifact_receiver", lambda _: delayed)
                task = asyncio.create_task(send(6, sources[0]))
                assert await asyncio.to_thread(entered.wait, 3)
                task.cancel()
                release.set()
                with pytest.raises(asyncio.CancelledError):
                    await task
            bot.set_message_reaction.assert_not_awaited()
            assert not list(root.glob("artifacts/managed/*/*/original/*"))
            ids = []
            for number, source in enumerate(sources, 1):
                actor, request, _, body = await send(number, source)
                assert actor == "100:root:200" and request == f"100:{number}"
                assert body.startswith("Attachment: " + source[0]) and (number != 1 or body.endswith("/status"))
                assert all(secret not in body for secret in ("../", "私有正文", "private-file", "secret", str(root)))
                ids.append(re.search(r'art_[0-9a-f]{16}', body).group())
            assert bot.set_message_reaction.await_count == 2
            return ids
        finally:
            await physical.stop()

    try:
        assert facet.open_tool_facet(str(root)) == 0
        ids = asyncio.run(run())
        assert facet.lifecycle_tool_facet(str(root), BEGIN_TURN, "turn-1") == 0
        tools = {tool["alias"]: tool for tool in json.loads(facet.describe_tool_facet(str(root)))["tools"]}
        for identity, (_, _, data) in zip(ids, sources, strict=True):
            result = _invoke(root, tools["inspect_artifact_info"], {"artifact_id": identity})
            assert result[1], result
            original = json.loads(result[4])["files"]["original"]["file_path"]
            assert Path(original).read_bytes() == data
        assert facet.lifecycle_tool_facet(str(root), END_TURN, "turn-1") == 0
    finally:
        queue.close()
        facet.close_tool_facet(str(root))


def test_channel_receiver_is_fenced_during_artifact_withdrawal(native_module, tmp_path):
    root = str(_root(tmp_path / "root"))
    try:
        assert facet.open_tool_facet(root) == 0
        receive = facet.channel_artifact_receiver(root)
        assert receive is not None
        entry = "pal.plugins_builtin.artifact.native_tools"
        assert json.loads(fixture_calls.stage_tool_generation(root, 1, 2, entry, False))["ok"]
        assert facet.channel_artifact_receiver(root) is None
        with pytest.raises(RuntimeError, match="detached"):
            receive("telegram", "notes.md", "text/markdown", b"later")
        assert fixture_calls.release_tool_generation(root, 2) == 0
        assert receive("telegram", "notes.md", "text/markdown", b"retry").abort()
    finally:
        facet.close_tool_facet(root)
    assert facet.channel_artifact_receiver(root) is None
