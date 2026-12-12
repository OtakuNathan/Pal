"""Portable oracle and plugin-only process share no model implementation."""
import json
import os
from pathlib import Path
import subprocess
import sys

from tests.isolated_demo.developer.test_native_memory_review_control import _legacy


INPUT = """
import asyncio, json, sys
from pathlib import Path
from pal.memory.dreaming.clustering import Cluster
from pal.memory.dreaming.contracts import DreamingConfig
from pal.memory.dreaming.pipeline import DreamingPipeline
from pal.memory.storage import MemoryStorage

config = DreamingConfig(endpoint_id="merge", review_endpoint_id="review")
storage = MemoryStorage(Path(sys.argv[1]))
storage.create_initial()
cluster = Cluster("cluster", "fact", tuple(
    dict(document_id=f"fact:{i}", document_kind="fact", scope="global", content_revision=1,
         title="接口", summary="Explicit interfaces", search_text="explicit", topics=["API"])
    for i in (1, 2)))
"""


ORACLE = INPUT + """
from tests.test_memory_dreaming import ReviewingLLM

class Endpoints(ReviewingLLM):
    async def respond(self, request):
        answer = await super().respond(request)
        responses.append(answer.response.text)
        return answer

    def _endpoint_facts(self, *, preferred_endpoint_id, **_):
        merge = preferred_endpoint_id == "merge"
        return dict(endpoint_id=preferred_endpoint_id, model_id="model-" + preferred_endpoint_id,
                    route_origin="offline", wire_shape="completion", replay_compatible_bindings=[],
                    capabilities={"wide": 2**100}, max_output_tokens=8000 if merge else 12000,
                    thinking_levels=["high", "low"] if merge else ["high", "off"])

responses = []
llm = Endpoints()
pipeline = DreamingPipeline(llm=llm, config=config, storage=storage)
results = asyncio.run(pipeline.process([cluster]))
assert len(llm.calls) == 2 and results[0].merges
print(json.dumps(dict(fingerprint=pipeline.config_fingerprint,
    facts=pipeline.models, responses=responses, results=[item.model_dump() for item in results],
    calls=[dict(system=request.messages[0].text, user=request.messages[1].text,
        scope=request.logical_scope_id, purpose=request.metadata["purpose"],
        endpoint=request.metadata["preferred_endpoint_id"], level=request.policy.thinking_level,
        output=request.policy.max_output_tokens, timeout=request.metadata["timeout_seconds"])
        for request in llm.calls])))
"""


ISOLATED = """
import sys
class Guard:
    def find_spec(self, fullname, path, target=None):
        if fullname in {"pal.llm", "pal.core", "_pal_native_resident"}:
            raise AssertionError(fullname)
sys.meta_path.insert(0, Guard())
""" + INPUT + """
from pal.shared.isolated_text import TextMeasurement, TextCompletion
from pal.shared.native_text_endpoint import text_endpoint_from_capture

oracle = json.load(sys.stdin)
class TextModel:
    def __init__(self):
        self.calls = []
        self.measured = []
    def capture(self, preferred=None):
        facts = dict(oracle["facts"][preferred])
        facts["capabilities_wire"] = json.dumps(facts.pop("capabilities"))
        facts["direct_projection"] = False
        for name in ("context_window", "max_output_tokens", "max_output_tokens_upper_limit"):
            if facts[name] is not None:
                facts[name] = str(facts[name])
        return text_endpoint_from_capture(preferred, json.dumps(facts))
    async def measure(self, request):
        self.measured.append(request)
        return TextMeasurement(True, 300)
    async def generate(self, request):
        assert any(request is measured for measured in self.measured)
        self.calls.append(dict(system=request.system, user=request.user, scope=request.scope, purpose=request.purpose,
            endpoint=request.endpoint.endpoint_id, level=request.policy.thinking_level,
            output=request.policy.max_output_tokens, timeout=request.policy.timeout_seconds))
        text = oracle["responses"][len(self.calls) - 1]
        return TextCompletion(text, "stop", 300, 80, 0.25)

model = TextModel()
pipeline = DreamingPipeline(model=model, config=config, storage=storage)
assert pipeline.config_fingerprint == oracle["fingerprint"]
results = asyncio.run(pipeline.process([cluster]))
assert model.calls == oracle["calls"], model.calls
assert [item.model_dump() for item in results] == oracle["results"]
assert pipeline.usage == dict(calls=2, input_tokens=600, output_tokens=160, cost=0.5)
assert asyncio.run(pipeline.process([cluster])) == results and len(model.calls) == 2
oracle["facts"]["review"]["model_id"] = "replacement"
try:
    asyncio.run(pipeline.process([cluster]))
except RuntimeError as exc:
    assert "configuration changed" in str(exc)
else:
    raise AssertionError("stale cache admitted")
assert len(model.calls) == 2
"""


def test_dreaming_without_python_model_or_core_matches_pinned_oracle(tmp_path):
    oracle = _legacy(tmp_path / "legacy", ORACLE, {})
    checkout = Path(__file__).resolve().parents[3]
    prefix = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    python = [str(Path(prefix) / "bin/python"), "-I"] if prefix else [sys.executable]
    result = subprocess.run([*python, "-c", ISOLATED, str(tmp_path / "isolated")],
                            cwd=checkout, input=json.dumps(oracle), text=True, capture_output=True, timeout=20)
    assert result.returncode == 0, result.stderr
