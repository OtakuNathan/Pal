"""Portable oracle and plugin-only process share no model implementation."""
import json
import os
from pathlib import Path
import subprocess
import sys

import pytest

from tests.isolated_demo.developer.test_native_memory_review_control import _legacy


INPUT = """
import asyncio, json, sys
from pathlib import Path
from pal.memory.dreaming.clustering import Cluster
from pal.memory.dreaming.contracts import DreamingConfig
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
from pal.memory.dreaming.pipeline import DreamingPipeline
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
                    capabilities={"wide": 2**100, "small": 1e-7, "ratio": 0.125}, max_output_tokens=8000 if merge else 12000,
                    thinking_levels=["high", "low"] if merge else ["high", "off"])

responses = []
llm = Endpoints()
pipeline = DreamingPipeline(llm=llm, config=config, storage=storage)
results = asyncio.run(pipeline.process([cluster]))
assert len(llm.calls) == 2 and results[0].merges
print(json.dumps(dict(fingerprint=pipeline.config_fingerprint,
    corrected=[[q.messages[0].text, q.messages[1].text] for q in
        (pipeline._request({"内容": 1.2}, kind=k, review=r, correction="检查字段")
         for k, r in (("case", False), ("fact", False), ("case", True)))],
    facts=pipeline.models, responses=responses, results=[item.model_dump() for item in results],
    calls=[dict(system=request.messages[0].text, user=request.messages[1].text,
        scope=request.logical_scope_id, purpose=request.metadata["purpose"],
        endpoint=request.metadata["preferred_endpoint_id"], level=request.policy.thinking_level,
        output=request.policy.max_output_tokens, timeout=request.metadata["timeout_seconds"])
        for request in llm.calls])))
"""


ISOLATED = """
import sys
native = sys.argv[2] == "native"
class Guard:
    def find_spec(self, fullname, path, target=None):
        if native and fullname == "pal.memory.dreaming.pipeline":
            raise AssertionError(fullname)
        if fullname in {"pal.llm", "pal.core", "_pal_native_resident"}:
            raise AssertionError(fullname)
sys.meta_path.insert(0, Guard())
""" + INPUT + """
from pal.plugins.native_text import NativeTextRun, TextInvocationError
from pal.plugins.native_text_mailbox import NativeTextMailbox, take_text_request, settle_text_request
from pal.shared.isolated_text import IsolatedTextRequest, TextPolicy

oracle = json.load(sys.stdin)
def capture_payload(preferred):
    facts = dict(oracle["facts"][preferred])
    facts["capabilities_wire"] = json.dumps(facts.pop("capabilities"))
    facts["direct_projection"] = False
    for name in ("context_window", "max_output_tokens", "max_output_tokens_upper_limit"):
        if facts[name] is not None:
            facts[name] = str(facts[name])
    return json.dumps(facts)

calls, measured = [], []
async def exchange(wire):
    operation, key, scope, purpose, system, user, output, level, timeout_ms = wire
    if operation == "measure":
        measured.append(wire[1:])
        return ("measurement", True, 300)
    assert operation == "generate" and wire[1:] in measured
    calls.append(dict(system=system, user=user, scope=scope, purpose=purpose,
        endpoint=key, level=level, output=output, timeout=timeout_ms / 1000))
    text = oracle["responses"][len(calls) - 1]
    return ("completion", text, "stop", 300, 80, 0.25)

captures = tuple((name, capture_payload(name)) for name in ("merge", "review"))
model = NativeTextRun("merge", captures, exchange)
assert model.capture() is model.capture("merge")
if native:
    from pal.plugins_builtin.dreaming.image import DreamingImage
    from pal.plugins_builtin.dreaming.batch import NativePipeline
    image = DreamingImage()
    pipeline = NativePipeline(model=model, config=config, storage=storage, image=image, session="")
else:
    from pal.memory.dreaming.pipeline import DreamingPipeline
    pipeline = DreamingPipeline(model=model, config=config, storage=storage)
for (kind, review), expected in zip((("case", False), ("fact", False), ("case", True)), oracle["corrected"], strict=True):
    corrected = pipeline._request({"内容": 1.2}, kind=kind, review=review, correction="检查字段")
    assert [corrected.system, corrected.user] == expected
assert pipeline.config_fingerprint == oracle["fingerprint"]
results = asyncio.run(pipeline.process([cluster]))
assert calls == oracle["calls"], calls
assert [item.model_dump() for item in results] == oracle["results"]
assert pipeline.usage == dict(calls=2, input_tokens=600, output_tokens=160, cost=0.5)
assert asyncio.run(pipeline.process([cluster])) == results and len(calls) == 2
model.retire()
try:
    asyncio.run(pipeline.process([cluster]))
except RuntimeError as exc:
    assert "configuration changed" in str(exc)
else:
    raise AssertionError("stale cache admitted")
assert len(calls) == 2
oracle["facts"]["review"]["model_id"] = "replacement"
pipeline.model = NativeTextRun("merge", (captures[0], ("review", capture_payload("review"))), exchange)
try:
    asyncio.run(pipeline.process([cluster]))
except RuntimeError as exc:
    assert "configuration changed" in str(exc)
else:
    raise AssertionError("changed model reused stale cache")
assert len(calls) == 2

if native:
    image.close()

async def failures():
    replies = [("measurement", False, 50000), ("completion", "partial", "length", 10, 2, 0.0),
               ("failure", "submitted", "provider", "HTTP 429")]
    async def submit(wire):
        assert wire[-1] == 2
        return replies.pop(0)
    run = NativeTextRun(None, captures, submit)
    try:
        run.capture()
    except ValueError:
        pass
    else:
        raise AssertionError("selected implicit fallback")
    request = IsolatedTextRequest(run.capture("merge"), "private", "review", "system", "user", TextPolicy(10, "low", 0.0015))
    other = NativeTextRun(None, captures, submit)
    try:
        await other.generate(request)
    except RuntimeError as exc:
        assert "configuration changed" in str(exc)
    else:
        raise AssertionError("reused a foreign capture")
    assert not (await run.measure(request)).ready
    assert (await run.generate(request)).finish_reason == "length"
    try:
        await run.generate(request)
    except TextInvocationError as exc:
        assert exc.kind == "provider" and exc.submission == "submitted" and exc.diagnostic == "HTTP 429"
    else:
        raise AssertionError("lost failure")
    assert not replies
asyncio.run(failures())

async def cancellation():
    mailbox = NativeTextMailbox("merge", captures)
    request = IsolatedTextRequest(mailbox.model.capture(), "private", "review", "system", "user", TextPolicy(10, "low", 2))
    pending = asyncio.create_task(mailbox.model.generate(request))
    await asyncio.sleep(0)
    ticket, wire = await asyncio.to_thread(take_text_request, mailbox.token)
    assert wire[0] == "generate" and wire[-1] == 2000
    try:
        await mailbox.model.measure(request)
    except TextInvocationError as error:
        assert error.kind == "busy" and error.submission == "not_submitted"
    else:
        raise AssertionError("concurrent request admitted")
    pending.cancel()
    await asyncio.sleep(0)
    assert not pending.done()
    try:
        mailbox.close()
    except RuntimeError as error:
        assert "outstanding" in str(error)
    else:
        raise AssertionError("closed before physical settlement")
    def settle():
        result = ("completion", "answer", "stop", 1, 1, 0.0)
        assert settle_text_request(mailbox.token, "stale", result) == 0
        assert settle_text_request(mailbox.token, ticket, result) == 1
        assert settle_text_request(mailbox.token, ticket, result) == 0
    await asyncio.to_thread(settle)
    try:
        await pending
    except asyncio.CancelledError:
        pass
    else:
        raise AssertionError("lost cancellation")
    mailbox.close()
    assert mailbox.descriptor == -1
    assert settle_text_request(mailbox.token, ticket, ("measurement", True, 1)) == 0
asyncio.run(cancellation())
"""


@pytest.mark.parametrize("adapter", ["portable", "native"])
def test_dreaming_without_python_model_or_core_matches_pinned_oracle(tmp_path, adapter):
    oracle = _legacy(tmp_path / "legacy", ORACLE, {})
    checkout = Path(__file__).resolve().parents[3]
    prefix = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if not prefix and adapter == "native":
        pytest.skip("requires the installed Dreaming image")
    python = [str(Path(prefix) / "bin/python"), "-I"] if prefix else [sys.executable]
    result = subprocess.run([*python, "-c", ISOLATED, str(tmp_path / "isolated"), adapter],
                            cwd=checkout, input=json.dumps(oracle), text=True, capture_output=True, timeout=20)
    assert result.returncode == 0, result.stderr
