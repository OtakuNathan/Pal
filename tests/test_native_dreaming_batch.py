"""Exercise both production adapters with the same portable fixtures."""
import asyncio
import json
from functools import partial

import pytest

from pal.plugins_builtin.dreaming.batch import NativePipeline
from tests.native_dreaming_fixture import attempt_image, dreaming_image  # noqa: F401
from tests import test_memory_dreaming as portable


@pytest.mark.parametrize("name", [
    "test_length_splits_batches_and_reviews_only_complete_outputs",
    "test_single_truncated_group_does_not_block_other_reviewed_merges",
    "test_request_budget_is_half_effective_output_including_prompt_and_review",
    "test_dreaming_uses_low_reasoning_independent_of_conversation",
    "test_case_identity_is_required_even_when_text_is_identical",
])
def test_portable_pipeline_contract(name, attempt_image, monkeypatch):
    monkeypatch.setattr(portable, "DreamingPipeline", partial(NativePipeline, image=attempt_image, session="fixture"))
    portable.DreamingTests(name).debug()


def test_plan_rejects_stale_receipts_and_pins_image(attempt_image):
    plan = attempt_image.open_plan()

    def step(ticket, event, **payload):
        return json.loads(plan(json.dumps(dict(ticket=ticket, event=event, **payload))))

    with pytest.raises(ValueError):
        step(0, "start", limit=0, kinds=[])
    assert step(0, "start", limit=3, kinds=["fact", "case"])["op"] == "budget"
    with pytest.raises(RuntimeError, match="busy"):
        attempt_image.close()
    with pytest.raises(ValueError):
        step(0, "fits")
    with pytest.raises(ValueError):
        step(1, "approved")
    assert step(1, "fits")["op"] == "merge"
    assert step(2, "invalid")["decision"] == "correct"
    assert step(3, "invalid")["decision"] == "correct"
    assert step(4, "invalid")["op"] == "failed"
    with pytest.raises(ValueError):
        step(5, "parsed")
    plan(None)
    with pytest.raises(RuntimeError, match="retired"):
        step(5, "parsed")


@pytest.mark.parametrize("mode", ["cancel", "truncated", "rejected", "invalid", "transport"])
def test_review_exit_paths(attempt_image, mode):
    from pal.shared.isolated_text import TextCompletion, TextEndpoint, TextMeasurement

    calls = []
    class Model:
        def capture(self, preferred=None):
            return TextEndpoint("fixture", 32768, ("off",), "{}")

        async def measure(self, request):
            return TextMeasurement(True, None)

        async def generate(self, request):
            data = json.loads(request.user)
            calls.append(request.purpose)
            if "candidate" in data:
                if mode == "cancel":
                    raise asyncio.CancelledError
                if mode == "transport":
                    raise RuntimeError("provider refused")
                text = "invalid" if mode == "invalid" else '{"approved":true,"issues":["conflict"]}'
                return TextCompletion(text, "length" if mode == "truncated" else "stop", 1, 1, 0)
            group, = data["clusters"]
            refs = [doc["document_id"] for doc in group["members"]]
            merge = {"source_refs": refs, "entry": {"title": "Explicit APIs", "summary": "Nathan prefers explicit public APIs.",
                     "search_text": "Nathan explicit APIs interfaces", "topics": ["API"]}, "reason": "Same preference"}
            return TextCompletion(json.dumps({"clusters": [{"cluster_id": "one", "keep_refs": [], "merges": [merge]}]}),
                                  "stop", 1, 1, 0)

    case = portable.DreamingTests()
    case.setUp()
    try:
        pipeline = NativePipeline(image=attempt_image, model=Model(), config=portable.DreamingConfig(),
                                  storage=case.storage, session="fixture")
        group = portable.Cluster("one", "fact", tuple(case.provider.repository.get_document(ref) for ref in case.refs))
        if mode in {"cancel", "invalid", "transport"}:
            with pytest.raises({"cancel": asyncio.CancelledError, "invalid": ValueError, "transport": RuntimeError}[mode]):
                asyncio.run(pipeline.process([group]))
        else:
            result, = asyncio.run(pipeline.process([group]))
            assert not result.merges and set(result.keep_refs) == set(case.refs)
        assert calls == ["memory_dreaming_merge"] + ["memory_dreaming_review"] * (3 if mode == "invalid" else 1)
        assert (pipeline._cached(group) is not None) == (mode == "rejected")
        attempt_image.close()
    finally:
        case.tearDown()


def test_review_guard_checks_current_head_private_candidate_and_deletions(attempt_image, tmp_path):
    from pal.memory.storage import MemoryStorage

    storage = MemoryStorage(tmp_path)
    head = storage.create_initial()
    with storage.connection(write=True) as db:
        db.execute("INSERT INTO generations VALUES ('private','created',NULL,NULL,0)")
        db.execute("INSERT INTO deleted_memories VALUES (?, 'now')", ("忘记:1",))

    async def exercise():
        guard = attempt_image.source_guard
        assert await guard(tmp_path) == head
        assert await guard(tmp_path, head, candidate="private", refs=frozenset({"other"})) == head
        for expected, candidate in [("old", ""), (head, "missing"), (head, head)]:
            with pytest.raises(RuntimeError, match="source changed"):
                await guard(tmp_path, expected, candidate=candidate)
        with pytest.raises(RuntimeError, match="withdrawn"):
            await guard(tmp_path, head, refs=frozenset({"other", "忘记:1"}))
        with storage.connection(write=True) as db:
            db.execute("UPDATE generations SET collected=1 WHERE generation_id='private'")
        with pytest.raises(RuntimeError, match="source changed"):
            await guard(tmp_path, head, candidate="private")
        with storage.connection(write=True) as db:
            db.execute("UPDATE generation_bindings SET provider_id='replacement'")
        with pytest.raises(RuntimeError, match="source changed"):
            await guard(tmp_path, head)

    asyncio.run(exercise())


def test_dreaming_revision_flush_matches_portable_and_refuses_stale_terms(attempt_image, tmp_path, monkeypatch):
    from contextlib import closing
    from pal.plugins_builtin.dreaming import image
    from tests.test_native_revision_archive import _revision, _storage, _table

    snapshots = []
    for native in (False, True):
        root = tmp_path / ("native" if native else "portable")
        storage = _storage(root, None)
        with closing(storage.open()) as repo:
            _revision(repo, "old", ("next",))
            _revision(repo, "archived", archived=1)
            if native:
                tokenize = image.archive_terms_facet

                def change_rows(batch):
                    assert "original_index" not in batch and "private" not in batch
                    with closing(storage.open()) as writer:
                        _revision(writer, "second", title="新条目")
                    return tokenize(batch)

                with monkeypatch.context() as patch:
                    patch.setattr(image, "archive_terms_facet", change_rows)
                    with pytest.raises(RuntimeError, match="revisions changed"):
                        asyncio.run(attempt_image.flush_revisions(root, "initial"))
                assert not _table(storage, "archive_records")
                assert not _table(storage, "archive_fts")
                for _ in range(2):
                    asyncio.run(attempt_image.flush_revisions(root, "initial"))
                with storage.connection(write=True) as db:
                    db.execute("UPDATE generation_bindings SET provider_id='replacement'")
                with pytest.raises(RuntimeError, match="revision archive failed"):
                    asyncio.run(attempt_image.flush_revisions(root, "initial"))
            else:
                _revision(repo, "second", title="新条目")
                storage.flush_revisions(repo)
        records = [row[:5] for row in _table(storage, "archive_records")]
        assert len(records) == 2
        snapshots.append((sorted(records), sorted(_table(storage, "archive_fts"))))
    assert snapshots[0] == snapshots[1]


def test_native_preview_copies_once_and_purges_only_the_private_candidate(attempt_image):
    from contextlib import closing
    import sqlite3

    fixture = portable.DreamingTests()
    fixture.setUp()
    try:
        storage = fixture.storage
        root = storage.root.parent
        removed, kept = fixture.refs
        key = "a" * 32
        target = storage.root / "dry_runs" / key
        target.mkdir(parents=True)
        with storage.connection(write=True) as db:
            db.execute("INSERT INTO deleted_memories VALUES (?, 'now')", (removed,))
        before = asyncio.run(attempt_image.evidence(root, fixture.head))
        generation = asyncio.run(attempt_image.preview_candidate(root, fixture.head, key))
        assert set(attempt_image.snapshot(target, generation)) == {kept}
        assert not (target / "memory/source.sqlite3").exists()
        with closing(sqlite3.connect(target / "memory/archive.sqlite3")) as db:
            assert db.execute("SELECT generation_id,published_at FROM generations").fetchall() == [(generation, None)]
            assert db.execute("SELECT * FROM memory_head").fetchall() == []
            assert db.execute("SELECT document_id FROM deleted_memories").fetchall() == [(removed,)]
        with pytest.raises(RuntimeError, match="directory creation"):
            asyncio.run(attempt_image.preview_candidate(root, fixture.head, key))
        assert asyncio.run(attempt_image.evidence(root, fixture.head)) == before
        assert storage.current() == fixture.head
        assert set(attempt_image.snapshot(target, generation)) == {kept}
    finally:
        fixture.tearDown()


def test_native_candidate_reader_blocks_collection_until_cancellation(attempt_image, tmp_path):
    import fcntl
    from pal.memory.storage import MemoryStorage

    storage = MemoryStorage(tmp_path)
    source = storage.create_initial()

    async def run():
        candidate, _ = await attempt_image.reserve(tmp_path, source)
        lock = storage.path(candidate).parent / "readers.lock"
        with lock.open("rb") as collector:
            with pytest.raises(RuntimeError, match="source changed"):
                async with attempt_image.pin_candidate(tmp_path, "stale", candidate):
                    pytest.fail("stale source admitted")
            fcntl.flock(collector, fcntl.LOCK_EX | fcntl.LOCK_NB)
            with pytest.raises(RuntimeError, match="pin failed"):
                async with attempt_image.pin_candidate(tmp_path, source, candidate):
                    pytest.fail("exclusive collector was bypassed")
            fcntl.flock(collector, fcntl.LOCK_UN)
            admitted = asyncio.Event()

            async def review():
                async with attempt_image.pin_candidate(tmp_path, source, candidate):
                    admitted.set()
                    await asyncio.Future()

            task = asyncio.create_task(review())
            await asyncio.wait_for(admitted.wait(), 5)
            with pytest.raises(RuntimeError, match="busy"):
                attempt_image.close()
            with pytest.raises(BlockingIOError):
                fcntl.flock(collector, fcntl.LOCK_EX | fcntl.LOCK_NB)
            task.cancel()
            with pytest.raises(asyncio.CancelledError):
                await task
            fcntl.flock(collector, fcntl.LOCK_EX | fcntl.LOCK_NB)
            attempt_image.close()

    asyncio.run(run())
