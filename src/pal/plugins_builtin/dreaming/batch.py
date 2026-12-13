"""Bind the Dreaming image's immutable request heads and batch effects to physical ports."""
from __future__ import annotations

import asyncio
from dataclasses import replace
import json

from pal.foundation.diagnostics import diagnostic_text, exception_reason
from pal.memory.dreaming.contracts import (
    BatchResult, ClusterResult, ReviewResult, DreamingCapacityError, DreamingOutputLimitError, keep_result,
)
from pal.memory.mutations import content_hash
from pal.plugins_builtin.dreaming.image import DreamingImage
from pal.shared.isolated_text import IsolatedTextRequest, TextPolicy


class NativePipeline:
    def __init__(self, *, image: DreamingImage, model, config, storage, session: str):
        self.image, self.model, self.config, self.storage = image, model, config, storage
        merge = config.endpoint_id or model.capture().endpoint_id
        self.models = {"merge": model.capture(merge), "review": model.capture(config.review_endpoint_id or merge)}
        profile = image.profile(self.models, config, session)
        self.config_fingerprint = profile["fingerprint"]
        self.endpoints = profile["endpoints"]
        self._correction = profile["correction"]
        self._heads = {}
        for head in profile["heads"]:
            policy = head["policy"]
            self._heads[head["kind"]] = IsolatedTextRequest(
                self.models[head["route"]], profile["scope"], head["purpose"], head["system"], "",
                TextPolicy(policy["output"], policy["thinking"], policy["timeout"]),
            )
        self._input_overhead = {}
        self.usage = dict(calls=0, input_tokens=0, output_tokens=0, cost=0.0)

    def assert_configuration(self):
        for purpose, endpoint in self.endpoints.items():
            if self.model.capture(endpoint) != self.models[purpose]:
                raise RuntimeError("dreaming endpoint configuration changed during the run")

    def fingerprint(self, cluster):
        return content_hash({"input": cluster.payload(), "configuration": self.config_fingerprint})

    def _cached(self, cluster):
        return self.image.lookup(self.storage, self.fingerprint(cluster), cluster)

    def _save(self, cluster, result, record):
        self.image.save(self.storage, self.fingerprint(cluster), self.config_fingerprint, cluster, result, record)

    def _pending(self, clusters):
        self.assert_configuration()
        orders = self.image.pending(self.storage, ((self.fingerprint(row), row) for row in clusters))
        results, pending = {}, []
        for cluster, order in zip(clusters, orders, strict=True):
            if order is None:
                pending.append(cluster)
            elif "cached" in order:
                results[cluster.cluster_id] = ClusterResult.model_validate_json(order["cached"])
            else:
                result = keep_result(cluster, order["keep"])
                self._save(cluster, result, {"no_changes": True})
                results[cluster.cluster_id] = result
        return results, pending

    def _request(self, payload, *, kind, review=False, correction=""):
        head = self._heads["review" if review else kind]
        system = head.system + self._correction + correction if correction else head.system
        return replace(head, system=system, user=json.dumps(payload, ensure_ascii=False, allow_nan=False))

    async def _fits(self, payload, *, kind, review=False):
        return await self._fits_request(self._request(payload, kind=kind, review=review), kind, review)

    async def _fits_request(self, request, kind, review):
        advice = await self.model.measure(request)
        key = (kind, review)
        fits = self.image.fits(request, advice.estimated_input_tokens, self._input_overhead.get(key),
                               self.config.input_tokens, ready=advice.ready)
        if fits is not None:
            return fits
        empty = await self.model.measure(self._request({}, kind=kind, review=review))
        self._input_overhead[key] = empty.estimated_input_tokens or 0
        return self.image.fits(request, advice.estimated_input_tokens, self._input_overhead[key], self.config.input_tokens)

    async def _generate(self, payload, *, kind, review, correction):
        self.assert_configuration()
        request = self._request(payload, kind=kind, review=review, correction=correction)
        if not await self._fits_request(request, kind, review):
            raise DreamingCapacityError("Complete request exceeds input budget")
        self.assert_configuration()
        async with asyncio.timeout(request.policy.timeout_seconds):
            response = await self.model.generate(request)
        receipt = self.image.completion(self.usage, response)
        self.usage = receipt["usage"]
        if receipt["outcome"] == "capacity":
            raise DreamingOutputLimitError("dreaming LLM output truncated: length; response: "
                                          + diagnostic_text(response.text, limit=None))
        if receipt["outcome"] != "complete":
            raise RuntimeError(diagnostic_text(
                f"dreaming LLM failed: {response.finish_reason}\n{response.text}\n" + response.diagnostic, limit=None))
        return response.text

    async def process(self, clusters, *, progress=None):
        results, pending = self._pending(clusters)
        resume = self.image.open_plan()
        try:
            await self._drive(resume, pending, results, len(clusters), progress)
        finally:
            # Cancellation and storage errors retire the plan before plugin unload.
            resume(None)
        self.assert_configuration()
        return [results[c.cluster_id] for c in clusters]

    async def _drive(self, resume, pending, results, total, progress):
        receipt = {"ticket": 0, "event": "start", "limit": self.config.max_clusters_per_request,
                   "kinds": [item.kind for item in pending]}
        parsed = {}
        candidate = None
        while True:
            step = json.loads(resume(json.dumps(receipt)))
            if step["progress"] and progress is not None:
                progress(len(results), total, dict(self.usage))
            op = step["op"]
            extra = {}
            if op == "done":
                return
            if op == "failed":
                raise ValueError(f"dreaming {step['decision']} failed structural validation")
            batch = pending[step["begin"]:step["end"]]
            item = batch[0]
            if op == "inspect":
                candidate = self.image.enrich(item, parsed.pop(item.cluster_id))
                event = "candidate" if candidate.merges else "unchanged"
            elif op == "commit":
                for cluster in batch:
                    result = keep_result(cluster, step["keep"]) if step["keep"] else candidate
                    record = step["record"]
                    if record is not None:
                        self._save(cluster, result, record)
                    results[cluster.cluster_id] = result
                event = "settled"
            elif "request" in step:
                order = step["request"]
                reviewing = order["review"]
                payload = ({"input": item.payload(), "candidate": candidate.model_dump()} if reviewing
                           else {"clusters": [row.payload() for row in batch]})
                if not order["submit"]:
                    fits = await self._fits(payload, kind=order["kind"], review=reviewing)
                    event = "fits" if fits else "full"
                else:
                    try:
                        text = await self._generate(payload, kind=order["kind"], review=reviewing,
                                                    correction=order["correction"])
                    except DreamingCapacityError as exc:
                        extra["detail"] = str(exc)
                        event = "capacity"
                    else:
                        # Only malformed model output is eligible for correction.
                        try:
                            if reviewing:
                                review = ReviewResult.model_validate_json(text)
                                extra["record"] = review.model_dump()
                                event = "reviewed"
                            else:
                                output = BatchResult.model_validate_json(text)
                                self.image.validate_batch(batch, output.clusters)
                                parsed = {row.cluster_id: row for row in output.clusters}
                                event = "parsed"
                        except ValueError as exc:
                            extra["detail"] = exception_reason(exc)
                            event = "invalid"
            else:
                raise RuntimeError("unknown Dreaming plan action")
            receipt = {"ticket": step["ticket"], "event": event, **extra}
