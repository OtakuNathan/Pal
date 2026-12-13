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
