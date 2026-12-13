"""Bind the Dreaming image's immutable request heads and batch effects to physical ports."""
from __future__ import annotations

import asyncio
from copy import deepcopy
from dataclasses import dataclass, replace
import json

from pal.foundation.diagnostics import diagnostic_text
from pal.memory.dreaming.contracts import (
    ClusterResult, DreamingCapacityError, DreamingOutputLimitError,
)
from pal.memory.dreaming.clustering import Cluster
from pal.plugins_builtin.dreaming.image import DreamingImage
from pal.shared.isolated_text import IsolatedTextRequest, TextPolicy


@dataclass(frozen=True, slots=True)
class _Prepared:
    source: Cluster
    payload: dict
    key: str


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
        return self.image.project_clusters([cluster], self.config_fingerprint)[0][1]

    def _cached(self, cluster):
        return self.image.lookup(self.storage, self.fingerprint(cluster), cluster)

    def _save(self, item: _Prepared, result, record):
        self.image.save(self.storage, item.key, self.config_fingerprint, item.source, result, record)

    def _pending(self, clusters):
        self.assert_configuration()
        # One detached level binds cache lookup, request bytes, validation and save.
        clusters = deepcopy(clusters)
        projected = self.image.project_clusters(clusters, self.config_fingerprint)
        prepared = [_Prepared(row, body, key) for row, (body, key) in zip(clusters, projected, strict=True)]
        orders = self.image.pending(self.storage, ((item.key, item.source) for item in prepared))
        results, pending, groups = {}, [], []
        for item, order in zip(prepared, orders, strict=True):
            cluster = item.source
            if "group" in order:
                groups.append(order["group"])
                pending.append(item)
            elif "cached" in order:
                results[cluster.cluster_id] = ClusterResult.model_validate_json(order["cached"])
            else:
                result = ClusterResult.model_validate(order["result"])
                self._save(item, result, order["record"])
                results[cluster.cluster_id] = result
        return results, pending, groups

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
        results, pending, groups = self._pending(clusters)
        resume = self.image.open_plan()
        try:
            await self._drive(resume, pending, groups, results, len(clusters), progress)
        finally:
            # Cancellation and storage errors retire the plan before plugin unload.
            resume(None)
        self.assert_configuration()
        return [results[c.cluster_id] for c in clusters]

    async def _drive(self, resume, pending, groups, results, total, progress):
        receipt = {"ticket": 0, "event": "start", "limit": self.config.max_clusters_per_request,
                   "groups": groups}
        while True:
            step = json.loads(resume(json.dumps(receipt, ensure_ascii=False, allow_nan=False)))
            del receipt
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
            if op == "commit":
                for prepared, row in zip(batch, step["results"], strict=True):
                    result = ClusterResult.model_validate(row)
                    record = step["record"]
                    if record is not None:
                        self._save(prepared, result, record)
                    results[prepared.source.cluster_id] = result
                event = "settled"
            elif "request" in step:
                order = step["request"]
                reviewing = order["review"]
                payload = ({"input": item.payload, "candidate": ClusterResult.model_validate(step["candidate"]).model_dump()} if reviewing
                           else {"clusters": [row.payload for row in batch]})
                if not order["submit"]:
                    fits = await self._fits(payload, kind=order["kind"], review=reviewing)
                    event = "fits" if fits else "full"
                else:
                    try:
                        extra["text"] = await self._generate(
                            payload, kind=order["kind"], review=reviewing, correction=order["correction"])
                    except DreamingCapacityError as exc:
                        extra["detail"] = str(exc)
                        event = "capacity"
                    else:
                        event = "generated"
                        if not reviewing:
                            extra["clusters"] = self.image.sources([row.source for row in batch])
            else:
                raise RuntimeError("unknown Dreaming plan action")
            receipt = {"ticket": step["ticket"], "event": event, **extra}
