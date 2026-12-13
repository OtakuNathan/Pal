"""Translate one native batch plan's effects to the isolated model and storage ports."""
from __future__ import annotations

import json

from pal.foundation.diagnostics import exception_reason
from pal.memory.dreaming.contracts import BatchResult, ReviewResult
from pal.memory.dreaming.pipeline import DreamingCapacityError, DreamingPipeline, keep_result
from pal.plugins_builtin.dreaming.image import DreamingImage


class NativePipeline(DreamingPipeline):
    def __init__(self, *, image: DreamingImage, model, config, storage, session: str):
        super().__init__(model=model, config=config, storage=storage, session=session,
                         validator=image.validate, classifier=image.classify,
                         enrich=image.enrich, cache=image, policy=image)
        self.image = image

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
        correction = ""
        parsed = {}
        candidate = None
        while True:
            step = json.loads(resume(json.dumps(receipt)))
            if step["progress"] and progress is not None:
                progress(len(results), total, dict(self.usage))
            op = step["op"]
            decision = step.get("decision")
            extra = {}
            if op == "done":
                return
            if op == "failed":
                raise ValueError(f"dreaming {decision} failed structural validation")
            batch = pending[step["begin"]:step["end"]]
            item = batch[0]
            if op == "inspect":
                candidate = self.enrich(item, parsed.pop(item.cluster_id))
                event = "candidate" if candidate.merges else "unchanged"
            elif op == "commit":
                for cluster in batch:
                    result = keep_result(cluster, step["keep"]) if step["keep"] else candidate
                    record = step["record"]
                    if record is not None:
                        self._save(cluster, result, record)
                    results[cluster.cluster_id] = result
                event = "settled"
            elif op in {"probe", "budget", "review_budget", "merge", "review"}:
                reviewing = op in {"review_budget", "review"}
                payload = ({"input": item.payload(), "candidate": candidate.model_dump()} if reviewing
                           else {"clusters": [row.payload() for row in batch]})
                if op in {"probe", "budget", "review_budget"}:
                    fits = await self._fits(payload, kind=item.kind, review=reviewing)
                    event = "fits" if fits else "full"
                else:
                    try:
                        text = await self._generate(payload, kind=item.kind, review=reviewing,
                                                    correction=correction if decision == "correct" else "")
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
                            correction = exception_reason(exc)
                            event = "invalid"
            else:
                raise RuntimeError("unknown Dreaming plan action")
            receipt = {"ticket": step["ticket"], "event": event, **extra}
