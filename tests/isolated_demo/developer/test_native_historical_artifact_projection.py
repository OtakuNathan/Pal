"""Closed historical ArtifactRef projection on the actual native Dialogue owner.

The original L1 descriptors survive ordinary generation. The composition
without a live Artifact owner exposes only the independently pinned
legacy unavailable-content text. No file path, resolver, or tool action
is introduced by this path.
"""
from __future__ import annotations

import asyncio
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys

import pytest

from pal.memory.persistence.journal import open_resident_journal
from tests.isolated_demo.developer.test_native_bundle_deployment import (
    _build, _command, _environment, _run, _seed, provider, compact_gate,
)  # noqa: F401


def _legacy_reference_oracle(tmp_path, message, prefix):
    root = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not root:
        pytest.skip("pinned independent legacy source required")
    legacy = Path(root).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    assert not subprocess.check_output(["git", "-C", str(legacy), "status", "--porcelain", "--", "src"], text=True).strip()
    home = tmp_path / "oracle-home"
    home.mkdir()
    script = """
import json, sys
from dataclasses import replace
from types import SimpleNamespace
from pathlib import Path
from pal.core.turn_executor import TurnExecutor
assert Path(sys.modules[TurnExecutor.__module__].__file__).resolve() == Path.cwd() / "src/pal/core/turn_executor.py"
from pal.llm.ir import ArtifactRefPartIR, TextPartIR, LLMRequestIR, GenerationPolicyIR, WireShape
from pal.llm.serde import message_from_payload, message_to_payload
from pal.llm.shapes.openai_completion import OpenAICompletionCodec
from pal.llm.shapes.base import ShapeContext
fixture = json.load(sys.stdin)
source = message_from_payload(fixture["message"])
prefix = fixture["prefix"]
source = replace(source, parts=(
    *source.parts,
    ArtifactRefPartIR(prefix + "historical-doc", "text", "private-note.txt", "A private archived note. 中文", "retired", ("private-action-do-not-expose",)),
    TextPartIR(" between historical references "),
    ArtifactRefPartIR(prefix + "historical-missing"),
    TextPartIR(" final historical caption"),
))
# Invoke the actual legacy projection, with no mounted artifact owner.
facade = SimpleNamespace(context=SimpleNamespace(port_registry={}))
projected = TurnExecutor._project_artifact_refs(facade, source, turn_id="closed-fixture", scope_key="pal:resident", capabilities={})
req = LLMRequestIR((projected,), (), GenerationPolicyIR(64, tool_choice="none"))
ctx = ShapeContext(WireShape.OPENAI_COMPLETION, "fixture-offline", "offline")
wire = OpenAICompletionCodec().encode(req, ctx).payload["messages"][0]
print(json.dumps({"raw": message_to_payload(source), "projected": wire}, ensure_ascii=False))
"""
    result = subprocess.run(
        [sys.executable, "-c", script], cwd=legacy,
        env={"PATH": os.environ["PATH"], "HOME": str(home), "PYTHONPATH": str(legacy / "src"),
             "PYTHONNOUSERSITE": "1", "LANG": "C.UTF-8"},
        input=json.dumps({"message": message, "prefix": prefix}), capture_output=True, text=True, timeout=20,
    )
    assert result.returncode == 0, result.stderr
    return json.loads(result.stdout)


async def _resident(root, executable, commands, *, extra=(), before_command=None, expected_exit=0):
    from itertools import count
    from pal.channel.endpoints.socket_protocol import read_socket_message
    from pal.tty.session import SocketSession

    proc = await asyncio.create_subprocess_exec(
        *_command(executable, root, *extra, entry="dialogue-resident-socket"),
        stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=_environment(),
    )
    errors = asyncio.create_task(proc.stderr.read())
    writer = None
    try:
        ready = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
        assert ready["event"] == "ready" and ready["restored"] and ready["common_resident"], ready
        reader, writer = await asyncio.open_unix_connection(root / "pal.sock")
        ids = count()
        session = SocketSession(reader, writer, read_socket_message, lambda: f"artifact-fixture-{next(ids)}")

        async def send(line):
            identity = await session.send(line)
            async def collect():
                return [frame async for frame in session.stream_response(identity)]
            frames = await asyncio.wait_for(collect(), 30)
            assert all(frame["request_id"] == identity for frame in frames)
            return frames

        replies = []
        for line in (*commands, "/quit"):
            if before_command is not None:
                before_command(line)
            if line == "/reset-confirmed":
                offer = await send("/reset")
                assert offer[-1]["type"] == "done", offer
                line = offer[0]["text"].splitlines()[-1]
                assert line.startswith("/reset confirm ")
            replies.append(await send(line))
        assert replies[-1][-1]["type"] == "done"
        await asyncio.wait_for(proc.wait(), 30)
        assert proc.returncode == expected_exit, (await errors).decode()
        return ready, replies[:-1]
    finally:
        if writer is not None:
            writer.close()
            await writer.wait_closed()
        if proc.returncode is None:
            proc.kill()
            await proc.wait()
        stderr = (await errors).decode(errors="replace")
        if proc.returncode or os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
            print(stderr)


def _seed_terminal_artifacts(db, ownership):
    """Use the real legacy model schema and completed tombstone fields."""
    from pal.artifact.models import ArtifactRecordModel, ArtifactRepresentationModel, ArtifactHotStateModel
    from pal.foundation.persistence import PalV2Database

    database = PalV2Database(db)
    database.initialize((ArtifactRecordModel, ArtifactRepresentationModel, ArtifactHotStateModel))
    try:
        metadata = {"retired_at": "2026-01-02T00:00:00+00:00",
                    "retirement_reason": "hot_ttl_expired", "managed_cleanup": "complete"}
        for artifact_id in ("historical-doc", "historical-missing"):
            ArtifactRecordModel.create(artifact_id=artifact_id, scope_key="pal:resident", turn_id="closed-fixture",
                                       kind="text", status="retired", metadata_blob=metadata)
        first = ArtifactRecordModel.artifact_id == "historical-doc"
        if ownership in ("pending", "pending_reset"):
            ArtifactRecordModel.update(metadata_blob={**metadata, "managed_cleanup": "pending"}).where(first).execute()
        elif ownership == "live_facet":
            scope = "facet-0123456789abcdef0123456789abcdef"
            ArtifactRecordModel.update(scope_key=scope, status="ready", metadata_blob={},
                                       original_path="never-opened-live-artifact", original_size_bytes=1).where(first).execute()
            ArtifactHotStateModel.create(hot_id="hot-live-fixture", artifact_id="historical-doc", scope_key=scope,
                                         last_accessed_at="2026-01-02T00:00:00+00:00",
                                         expires_at="2999-01-01T00:00:00+00:00",
                                         hard_expires_at="2999-01-01T00:00:00+00:00")
        elif ownership == "retiring":
            ArtifactRecordModel.update(status="retiring").where(first).execute()
        elif ownership == "foreign":
            ArtifactRecordModel.update(scope_key="other:conversation").where(first).execute()
        elif ownership == "retains_path":
            ArtifactRecordModel.update(original_path="never-opened-sentinel", original_size_bytes=1).where(first).execute()
        elif ownership == "cleanup_error":
            ArtifactRecordModel.update(metadata_blob={**metadata, "cleanup_error": "fixture"}).where(first).execute()
        elif ownership == "owned_source":
            ArtifactRecordModel.update(metadata_blob={**metadata, "_owned_source_root": "never-opened-sentinel"}).where(first).execute()
        elif ownership == "representation":
            ArtifactRepresentationModel.create(representation_id="rep-fixture", artifact_id="historical-doc",
                                               representation_kind="text")
        elif ownership == "hot":
            ArtifactHotStateModel.create(hot_id="hot-fixture", artifact_id="historical-doc", scope_key="pal:resident",
                                         last_accessed_at="fixture", expires_at="fixture", hard_expires_at="fixture")
        elif ownership == "mixed":
            ArtifactRecordModel.delete().where(first).execute()
        elif ownership == "malformed":
            database.peewee_db.execute_sql("UPDATE artifact_records SET metadata_blob='not json' WHERE artifact_id='historical-doc'")
        elif ownership == "duplicate_metadata":
            database.peewee_db.execute_sql("UPDATE artifact_records SET metadata_blob=? WHERE artifact_id='historical-doc'",
                                           ('{"retired_at":"fixture","retirement_reason":"fixture","managed_cleanup":"pending","managed_cleanup":"complete"}',))
    finally:
        database.close()


def _artifact_rows(db):
    with sqlite3.connect(db) as connection:
        return [connection.execute(f"SELECT * FROM {table} ORDER BY 1").fetchall()
                for table in ("artifact_records", "artifact_representations", "artifact_hot_states")]


@pytest.mark.parametrize("ownership", ["unavailable", "unowned", "retired", "retired_reset", "pending", "pending_reset",
                                       "retiring", "live_facet", "foreign", "retains_path", "cleanup_error", "owned_source",
                                       "representation", "hot", "mixed", "malformed", "duplicate_metadata"])
def test_native_closed_artifact_projection_preserves_raw_checkpoint(tmp_path, provider, ownership):
    root = tmp_path / "r"
    url, seen = provider
    db = _seed(root, url)
    executable = _build() / "pal-native"
    started = _run(executable, root, "first private historical question\n/quit\n")
    assert started[1]["event"] == "reply"
    journal = open_resident_journal(root)
    checkpoint = journal.read()
    assert checkpoint["sequence"] == 1
    messages = checkpoint["modules"]["memory"]["payload"]["l1_turns"][0]["messages"]
    index = next(i for i, message in enumerate(messages) if message["role"] == "user")
    oracle = _legacy_reference_oracle(tmp_path, messages[index], "unavailable:" if ownership == "unavailable" else "")
    raw, projected = oracle["raw"], oracle["projected"]
    messages[index] = raw
    assert journal.save(checkpoint) and journal.sequence == 2
    journal.close()
    has_schema = ownership not in ("unavailable", "unowned")
    if has_schema:
        _seed_terminal_artifacts(db, ownership)
        original_artifact_rows = _artifact_rows(db)

    ready, restored = asyncio.run(_resident(root, executable, ["question after historical attachment"]))
    assert ready["checkpoint"] == 2
    assert restored[0][-1]["type"] == "llm_done" and "answer 2" in json.dumps(restored)
    assert len(seen) == 2 and projected in seen[-1]["messages"]
    assert "private-action-do-not-expose" not in json.dumps(seen[-1])
    checkpoint = open_resident_journal(root, read_only=True).read()
    assert checkpoint["sequence"] == 5
    persisted = next(m for t in checkpoint["modules"]["memory"]["payload"]["l1_turns"]
                     for m in t["messages"] if m["message_id"] == raw["message_id"])
    assert persisted["parts"] == raw["parts"]

    if ownership == "pending_reset":
        # The passive Reset contract is unchanged. Compact, below, must not
        # reject a history rewrite based on ArtifactManager state or scope.
        ready, refused = asyncio.run(_resident(root, executable, ["/reset-confirmed", "question after refused reset"]))
        assert ready["checkpoint"] == 5
        assert refused[0][-1]["type"] == "error"
        assert '"checkpoint_code":11' in refused[0][-1]["error_text"], refused
        assert refused[1][-1]["type"] == "llm_done" and "answer 3" in json.dumps(refused[1]), refused
        assert len(seen) == 3 and projected in seen[-1]["messages"]
        assert not any("Produce a bounded continuity checkpoint" in json.dumps(body) for body in seen)
        checkpoint = open_resident_journal(root, read_only=True).read()
        persisted = next(m for t in checkpoint["modules"]["memory"]["payload"]["l1_turns"]
                         for m in t["messages"] if m["message_id"] == raw["message_id"])
        assert persisted["parts"] == raw["parts"]
        assert not list((root / "data/conversation-history").glob("*.jsonl"))
        if has_schema:
            assert _artifact_rows(db) == original_artifact_rows
        return

    if ownership == "retired_reset":
        ready, reset = asyncio.run(_resident(root, executable, ["/reset-confirmed", "question after reset"]))
        assert ready["checkpoint"] == 5
        assert reset[0][-1]["type"] == "done", reset
        assert reset[1][-1]["type"] == "llm_done" and "answer 3" in json.dumps(reset[1]), reset
        assert len(seen) == 3 and "historical-doc" not in json.dumps(seen[-1])
        assert "first private historical question" not in json.dumps(seen[-1])
        assert _artifact_rows(db) == original_artifact_rows
        archive = [json.loads(line) for file in (root / "data/conversation-history").glob("*.jsonl")
                   for line in file.read_text().splitlines()]
        assert any(row.get("message_id") == raw["message_id"] for row in archive)
        return

    ready, compacted = asyncio.run(_resident(root, executable, ["/compact", "question after compact"]))
    assert ready["checkpoint"] == 5
    assert compacted[0][-1]["type"] == "done" and "compacted" in json.dumps(compacted[0]), json.dumps(compacted)
    assert compacted[1][-1]["type"] == "llm_done" and "answer 4" in json.dumps(compacted[1]), compacted
    assert len(seen) == 4 and projected in seen[2]["messages"]
    assert "Produce a bounded continuity checkpoint" in json.dumps(seen[2])
    assert "historical-doc" not in json.dumps(seen[-1])
    assert "Private left summary" in json.dumps(seen[-1])
    # The daily archive uses the original visible text, not synthesized
    # model-only unavailable descriptions or artifact action strings.
    archive = [json.loads(line) for file in (root / "data/conversation-history").glob("*.jsonl")
               for line in file.read_text().splitlines()]
    row = next(item for item in archive if item.get("message_id") == raw["message_id"])
    assert row["text"] == "first private historical question between historical references  final historical caption"
    assert "historical-doc" not in row["text"]
    if has_schema:
        assert _artifact_rows(db) == original_artifact_rows
