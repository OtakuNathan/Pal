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

    group = dict(kind="fact", cluster_id="one", refs=["a"], members=[dict(document_id="a")])
    groups = [group, dict(kind="case", cluster_id="two", refs=["b"])]
    for limit, rows in [(0, []), (4, groups), (3, [group, group])]:
        with pytest.raises(ValueError):
            step(0, "start", limit=limit, groups=rows)
    assert step(0, "start", limit=3, groups=groups)["op"] == "budget"
    with pytest.raises(RuntimeError, match="busy"):
        attempt_image.close()
    with pytest.raises(ValueError):
        step(0, "fits")
    with pytest.raises(ValueError):
        step(1, "approved")
    assert step(1, "fits")["op"] == "merge"
    for event in ("invalid", "parsed", "reviewed"):
        with pytest.raises(ValueError):
            step(2, event, detail="bypass")
    with pytest.raises(ValueError):
        step(2, "generated", text="{}", clusters=[groups[1]])
    retry = step(2, "generated", text="PRIVATE MODEL TEXT", clusters=[group])
    assert retry["decision"] == "correct"
    assert retry["request"]["correction"] and "PRIVATE" not in str(retry)
    assert step(3, "generated", text="[]", clusters=[group])["decision"] == "correct"
    assert step(4, "generated", text="null", clusters=[group])["op"] == "failed"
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


def test_endpoint_replaced_during_measurement_never_submits(attempt_image):
    from pal.shared.isolated_text import TextEndpoint, TextMeasurement

    class Model:
        changed = False

        def capture(self, preferred=None):
            return TextEndpoint("test", 32768, ("off",), json.dumps({"changed": self.changed}))

        async def measure(self, request):
            self.changed = True
            return TextMeasurement(True, None)

        async def generate(self, request):
            pytest.fail("submitted a request against a changed endpoint")

    pipeline = NativePipeline(image=attempt_image, model=Model(), config=portable.DreamingConfig(),
                              storage=None, session="isolated")
    with pytest.raises(RuntimeError, match="configuration changed"):
        asyncio.run(pipeline._generate({}, kind="fact", review=False, correction=""))
    assert pipeline.usage["calls"] == 0


def test_completion_accounts_once_and_checks_overflow(attempt_image):
    from pal.shared.isolated_text import TextCompletion

    usage = dict(calls=2, input_tokens=100, output_tokens=10, cost=0.125)
    for reason, outcome in [("stop", "complete"), ("end_turn", "complete"), ("length", "capacity"), ("error", "failed")]:
        result = attempt_image.completion(usage, TextCompletion("partial", reason, 5, 8, 0.25))
        assert result == dict(outcome=outcome, usage=dict(calls=3, input_tokens=105, output_tokens=18, cost=0.375))
    with pytest.raises(ValueError, match="usage overflow"):
        attempt_image.completion(usage, TextCompletion("", "stop", 2**64 - 1, 1, 0))
    with pytest.raises(ValueError, match="cost overflow"):
        attempt_image.completion(dict(usage, cost=1e308), TextCompletion("", "stop", 1, 1, 1e308))
    assert usage == dict(calls=2, input_tokens=100, output_tokens=10, cost=0.125)


def test_cache_read_failure_never_issues_partial_keep(attempt_image):
    from pal.shared.isolated_text import TextEndpoint

    class Model:
        def capture(self, preferred=None):
            return TextEndpoint("test", 32768, (), "{}")

    case = portable.DreamingTests()
    case.setUp()
    try:
        storage = case.storage
        pipeline = NativePipeline(image=attempt_image, model=Model(), config=portable.DreamingConfig(),
                                  storage=storage, session="test")
        groups = [portable.Cluster(ref, "fact", (case.provider.repository.get_document(ref),))
                  for ref in case.refs[:2]]
        with storage.connection(write=True) as db:
            db.execute("INSERT INTO dreaming_batches VALUES (?, '[]', '{}', 'broken', 'fixture')",
                       (pipeline.fingerprint(groups[1]),))
        with pytest.raises(ValueError, match="cache record"):
            asyncio.run(pipeline.process(groups))
        assert pipeline._cached(groups[0]) is None
        assert pipeline.usage["calls"] == 0
    finally:
        case.tearDown()


def test_plan_owns_review_candidate_and_binds_original_member_order(attempt_image):
    plan = attempt_image.open_plan()

    def step(ticket, event, **payload):
        return json.loads(plan(json.dumps(dict(ticket=ticket, event=event, **payload))))

    def source(name, refs):
        return dict(cluster_id=name, kind="fact", members=[
            dict(document_id=ref, document_kind="fact", scope="global", topics=[ref], search_text=ref)
            for ref in refs])

    try:
        groups = [dict(cluster_id="first", kind="fact", refs=["a", "b"]),
                  dict(cluster_id="second", kind="fact", refs=["c"])]
        batch = [source("first", "ab"), source("second", "c")]
        assert step(0, "start", groups=groups, limit=2)["op"] == "probe"
        assert step(1, "fits")["op"] == "budget"
        assert step(2, "fits")["op"] == "merge"
        entry = dict(title="title", summary="summary", search_text="index", topics=[])
        merge = dict(source_refs=["a", "b"], entry=entry, reason="duplicate")
        merged = dict(cluster_id="first", keep_refs=[], merges=[merge])
        kept = dict(cluster_id="second", keep_refs=["c"], merges=[])
        raw = json.dumps(dict(clusters=[kept, merged]))
        with pytest.raises(ValueError):
            step(3, "generated", clusters=[source("first", "ba"), batch[1]], text=raw)
        budget = step(3, "generated", clusters=batch, text=raw)
        assert budget["op"] == "review_budget"
        original = budget["candidate"]
        assert original["merges"][0]["entry"]["topics"] == ["a", "b"]
        assert original["merges"][0]["entry"]["situation_text"] == ""
        request = step(4, "fits")
        assert request["candidate"] == original
        request["candidate"]["merges"].clear()
        for ticket, bad in [(5, dict(approved=1, issues=[])), (6, dict(approved=True, issues=[], extra=True))]:
            retry = step(ticket, "generated", text=json.dumps(bad))
            assert retry["decision"] == "correct" and retry["candidate"] == original
        approved = step(7, "generated", text='{"approved":true,"issues":[]}')
        assert approved["op"] == "commit" and approved["results"] == [original]
        following = step(8, "settled")
        assert following["results"] == [dict(kept, notes=[])]
        assert step(9, "settled")["op"] == "done"
    finally:
        plan(None)


def test_native_output_matches_strict_schema_before_enrichment(attempt_image):
    from copy import deepcopy
    from pal.memory.dreaming.contracts import BatchResult

    members = [dict(document_id=ref, document_kind="fact", scope="global", topics=[], search_text=ref)
               for ref in ("a", "b")]
    group = dict(cluster_id="one", kind="fact", refs=["a", "b"])
    cluster = dict(cluster_id="one", kind="fact", members=members)
    entry = dict(title="t", summary="s", search_text="x", topics=[])
    merge = dict(source_refs=["a", "b"], entry=entry, reason="duplicate")
    row = dict(cluster_id="one", keep_refs=[], merges=[merge])
    baseline = dict(clusters=[row])

    def generate(text):
        plan = attempt_image.open_plan()
        try:
            plan(json.dumps(dict(event="start", ticket=0, groups=[group], limit=1)))
            plan(json.dumps(dict(event="fits", ticket=1)))
            wire = dict(event="generated", ticket=2, text=text, clusters=[cluster])
            return json.loads(plan(json.dumps(wire)))
        finally:
            plan(None)

    raw = json.dumps(baseline)
    assert generate(raw)["op"] == "review_budget"
    for invalid in (raw + "\x00trailing", "\ufeff" + raw):
        with pytest.raises(ValueError):
            BatchResult.model_validate_json(invalid)
        assert generate(invalid)["decision"] == "correct"
    for path in ((), ("clusters", 0), ("clusters", 0, "merges", 0), ("clusters", 0, "merges", 0, "entry")):
        sample = deepcopy(baseline)
        fields = sample
        for key in path:
            fields = fields[key]
        for field in (*fields, "extra"):
            original = fields.get(field)
            for bad in (None, False, 1, [4], {}):
                fields[field] = bad
                text = json.dumps(sample)
                with pytest.raises(ValueError):
                    BatchResult.model_validate_json(text)
                assert generate(text)["decision"] == "correct", (path, field, bad)
            del fields[field]
            if field != "extra":
                assert generate(json.dumps(sample))["decision"] == "correct"
                fields[field] = original


def test_semantic_projection_preserves_request_bytes_and_cache_keys(attempt_image):
    from pal.memory.mutations import content_hash

    doc = dict(document_id="case:one", content_revision=23, document_kind="case",
               title="星云", summary="摘要", search_text="", scope="system",
               topics=["空", "a", "空", "⭐"], created_at="2026-10-01", use_count=389,
               payload={"z": {"b": 10**80, "a": [-0.0, 1e-7, True, None]},
                        "situation_text": "引号\"和换行\n", "result_text": "成功",
                        "task_text": "查找", "action_text": "确认", 'a"': ["\\", "\x00"]})
    ref = dict(doc, document_id="fact:two", document_kind="fact", summary="", payload={})
    group = portable.Cluster("g", "case", (doc,), (ref,))
    expected = group.payload()
    (actual, key), = attempt_image.project_clusters([group], "scope")
    assert json.dumps(actual, ensure_ascii=False) == json.dumps(expected, ensure_ascii=False)
    assert key == content_hash({"input": expected, "configuration": "scope"})
    doc["use_count"] += 1
    assert attempt_image.project_clusters([group], "scope") == [(actual, key)]
    assert attempt_image.project_clusters([group], "other")[0][1] != key
    ref["content_revision"] += 1
    assert attempt_image.project_clusters([group], "scope")[0][1] != key


@pytest.mark.parametrize("raw", ["1, \"extra\": 2", "null\x00false", "\ufeff{}", "{"])
def test_projection_rejects_invalid_opaque_fragments(attempt_image, raw):
    doc = dict(document_id="a", content_revision=1, document_kind="fact", scope="test",
               title="", summary="", search_text="", payload={"k": raw})
    with pytest.raises(ValueError, match="semantic document"):
        attempt_image._invoke(36, json.dumps([doc]))


def test_dreaming_measurement_cannot_rebind_source_or_cache(attempt_image, monkeypatch):
    from pal.shared.isolated_text import TextCompletion, TextEndpoint, TextMeasurement

    case = portable.DreamingTests()
    case.setUp()
    try:
        group = portable.Cluster("one", "fact", tuple(case.provider.repository.get_document(ref) for ref in case.refs))
        expected = json.dumps({"clusters": [group.payload()]}, ensure_ascii=False)

        class Model:
            def capture(self, preferred=None):
                return TextEndpoint("test", 32768, (), "{}")

            async def measure(self, request):
                group.members[0]["title"] = "changed after admission"
                return TextMeasurement(True, 10)

            async def generate(self, request):
                assert request.user == expected
                body = dict(clusters=[dict(cluster_id="one", keep_refs=case.refs, merges=[])])
                return TextCompletion(json.dumps(body), "stop", 1, 1, 0)

        pipeline = NativePipeline(image=attempt_image, model=Model(), config=portable.DreamingConfig(),
                                  storage=case.storage, session="test")
        original = pipeline.fingerprint(group)
        monkeypatch.setattr(portable.Cluster, "payload", lambda self: pytest.fail("legacy projection invoked"))
        result, = asyncio.run(pipeline.process([group]))
        assert pipeline._cached(group) is None
        # Prior plugin reloads may leave DTO classes from distinct generations.
        saved = attempt_image.lookup(case.storage, original, group)
        assert saved is not None and saved.model_dump() == result.model_dump()
    finally:
        case.tearDown()


def test_request_and_cache_identity_match_independent_python_owner(tmp_path, attempt_image):
    from tests.isolated_demo.developer.test_native_memory_review_control import _legacy
    from pal.shared.isolated_text import TextEndpoint

    facts = {"endpoint_id": "model", "thinking_levels": ["off", "low"], "max_output_tokens": 16000}
    doc = dict(document_id="fact:alpha", content_revision=5, document_kind="fact", scope="system",
               title="编译", summary="验证", search_text="", topics=["B", "A", "A"],
               payload={"nested": {"id": 2**96, "score": 0.00000012}, "origin": "本地"})
    refs = [dict(doc, document_id="fact:context", title="背景")]
    expected = _legacy(tmp_path, """
import json, sys
from types import SimpleNamespace
from pal.memory.dreaming.clustering import Cluster
from pal.memory.dreaming.contracts import DreamingConfig
from pal.memory.dreaming.pipeline import DreamingPipeline

facts, doc, refs = json.load(sys.stdin)
model = SimpleNamespace(metadata=lambda **kw: SimpleNamespace(endpoint_id="model", to_payload=lambda: facts))
pipeline = DreamingPipeline(llm=model, config=DreamingConfig(), storage=None)
group = Cluster("group", "fact", (doc,), tuple(refs))
request = pipeline._request({"clusters": [group.payload()]}, kind="fact")
print(json.dumps([pipeline.config_fingerprint, pipeline.fingerprint(group),
                  request.messages[0].text, request.messages[-1].text]))
""", [facts, doc, refs])

    class Model:
        def capture(self, preferred=None):
            return TextEndpoint("model", 16000, ("off", "low"), json.dumps(facts))

    pipeline = NativePipeline(image=attempt_image, model=Model(), config=portable.DreamingConfig(),
                              storage=None, session="local")
    group = portable.Cluster("group", "fact", (doc,), tuple(refs))
    (body, key), = attempt_image.project_clusters([group], pipeline.config_fingerprint)
    request = pipeline._request({"clusters": [body]}, kind="fact")
    assert [pipeline.config_fingerprint, key, request.system, request.user] == expected
