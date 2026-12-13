from __future__ import annotations

from pal.foundation.diagnostics import diagnostic_text, exception_reason

import asyncio
import json
from dataclasses import asdict

from pal.foundation import utc_now
from pal.shared.isolated_text import IsolatedTextModel, IsolatedTextRequest, TextPolicy
from pal.memory.contracts import L3CommitRequest
from pal.memory.mutations import _insert, content_hash, retire_document
from pal.memory.dreaming.clustering import Cluster, event_identity, identity, pair_fingerprint
from pal.memory.dreaming.contracts import (
    BatchResult, ClusterResult, COMMON_PROMPT, FACT_PROMPT, CASE_PROMPT,
    REVIEW_PROMPT, ReviewResult,
)


def validate_result(cluster: Cluster, result: ClusterResult) -> None:
    if result.cluster_id != cluster.cluster_id:
        raise ValueError("unknown cluster id")
    members = {doc["document_id"]: doc for doc in cluster.members}
    assigned = list(result.keep_refs)
    for merge in result.merges:
        assigned.extend(merge.source_refs)
        if any(ref not in members for ref in merge.source_refs):
            raise ValueError("merge includes a reference or an unknown primary member")
        sources = [members[ref] for ref in merge.source_refs]
        if len({identity(doc) for doc in sources}) != 1:
            raise ValueError("merge crosses kind, scope or task identity")
        keys = {doc["canonical_key"] for doc in sources if doc.get("canonical_key")}
        if len(keys) > 1:
            raise ValueError("merge contains conflicting canonical identities")
        if cluster.kind == "case":
            events = [event_identity(doc) for doc in sources]
            if not all(events) or len(set(events)) != 1:
                raise ValueError("case merge requires one shared explicit event identity on every source")
            for field in ("situation_text", "task_text", "action_text", "result_text"):
                if any((doc.get("payload") or {}).get(field) for doc in sources) and not getattr(merge.entry, field).strip():
                    raise ValueError("case merge dropped a populated STAR field")
        elif any(getattr(merge.entry, name) for name in ("situation_text", "task_text", "action_text", "result_text")):
            raise ValueError("fact merge contains case fields")
    if len(assigned) != len(set(assigned)) or set(assigned) != set(members):
        raise ValueError("every primary member must be accounted for exactly once")


def keep_result(cluster, note=""):
    return ClusterResult(cluster_id=cluster.cluster_id, keep_refs=[doc["document_id"] for doc in cluster.members], merges=[], notes=[note] if note else [])


class DreamingCapacityError(RuntimeError):
    """A complete request or response exceeds its bounded capacity."""


class DreamingOutputLimitError(DreamingCapacityError):
    """The provider truncated a response; none of its content is usable."""


def classify(cluster: Cluster) -> str:
    if cluster.kind == "case" and not any(
        event_identity(left) and event_identity(left) == event_identity(right)
        for index, left in enumerate(cluster.members) for right in cluster.members[index + 1:]
    ):
        return "No shared explicit event identity; similar incident descriptions remain separate"
    return "No duplicate candidate in this group" if len(cluster.members) < 2 else ""


def enrich_result(cluster, result):
    members = {doc["document_id"]: doc for doc in cluster.members}
    # Review the exact retrieval text that will be committed.
    for merge in result.merges:
        sources = [members[ref] for ref in merge.source_refs]
        merge.entry.search_text = "\n".join(dict.fromkeys([merge.entry.search_text, *[doc["search_text"] for doc in sources]]))
        merge.entry.topics = sorted(set(merge.entry.topics).union(*(doc["topics"] for doc in sources)))
    return result


class _PortablePolicy:
    def __init__(self, validate):
        self.validate = validate

    @staticmethod
    def endpoint_policy(facts, output):
        order = ("low", "off", "minimal", "medium", "high", "xhigh", "max")
        return next((level for level in order if level in facts.thinking_levels), None), min(output, facts.max_output_tokens or output)

    @staticmethod
    def fits(request, estimated, overhead, limit):
        total = (len(request.system) + len(request.user)) / 2 if estimated is None else estimated
        material = len(request.user) / 2 if estimated is None else max(0, estimated - overhead) + 32
        return material <= limit and total <= request.policy.max_output_tokens * 0.5

    def validate_batch(self, batch, results):
        by_id = {item.cluster_id: item for item in results}
        if len(by_id) != len(results) or set(by_id) != {item.cluster_id for item in batch}:
            raise ValueError("batch must return each supplied cluster exactly once")
        for cluster in batch:
            self.validate(cluster, by_id[cluster.cluster_id])

    @staticmethod
    def approved(review):
        return review.approved and not review.issues


class DreamingPipeline:
    def __init__(self, *, model: IsolatedTextModel, config, storage, session: str | None = None,
                 validator=validate_result, classifier=classify, enrich=enrich_result, cache=None, policy=None):
        self.policy = _PortablePolicy(validator) if policy is None else policy
        self.cache = cache
        self.enrich = enrich
        self.validate, self.classify = validator, classifier
        self.model, self.config, self.storage = model, config, storage
        endpoint = config.endpoint_id or model.capture().endpoint_id
        self.endpoints = {"merge": endpoint, "review": config.review_endpoint_id or endpoint}
        self.models = {}
        self.thinking = {}
        self.output_limits = {}
        for purpose, endpoint_id in self.endpoints.items():
            facts = model.capture(endpoint_id)
            self.models[purpose] = facts
            self.endpoints[purpose] = facts.endpoint_id
            self.thinking[purpose], self.output_limits[purpose] = self.policy.endpoint_policy(facts, config.output_tokens)
        identities = {key: json.loads(value.configuration_json) for key, value in self.models.items()}
        self.config_fingerprint = content_hash({"config": asdict(config), "algorithm_version": "merge_tree_v3", "models": identities,
            "endpoints": self.endpoints, "thinking": self.thinking, "prompts": [COMMON_PROMPT, FACT_PROMPT, CASE_PROMPT, REVIEW_PROMPT],
            "schemas": [BatchResult.model_json_schema(), ReviewResult.model_json_schema()]})
        self.scope = "memory:dreaming:" + (session or self.config_fingerprint)
        self.phase_callback = None
        self._input_overhead = {}
        self.usage = {"calls": 0, "input_tokens": 0, "output_tokens": 0, "cost": 0.0}

    def fingerprint(self, cluster):
        return content_hash({"input": cluster.payload(), "configuration": self.config_fingerprint})

    def assert_configuration(self):
        for purpose, endpoint in self.endpoints.items():
            if self.model.capture(endpoint) != self.models[purpose]:
                raise RuntimeError("dreaming endpoint configuration changed during the run")

    def _cached(self, cluster):
        if self.cache is not None:
            return self.cache.lookup(self.storage, self.fingerprint(cluster), cluster)
        with self.storage.connection() as connection:
            row = connection.execute("SELECT result_json,review_json FROM dreaming_batches WHERE fingerprint=?", (self.fingerprint(cluster),)).fetchone()
        if row is None:
            return None
        result = ClusterResult.model_validate_json(row[0])
        binding = json.loads(row[1])
        if binding.get("input_fingerprint") != self.fingerprint(cluster) or binding.get("output_hash") != content_hash(result.model_dump()):
            return None
        if result.merges and (not binding.get("review", {}).get("approved") or binding.get("review", {}).get("issues")):
            return None
        self.validate(cluster, result)
        return result

    def _save(self, cluster, result, review):
        if self.cache is not None:
            self.cache.save(self.storage, self.fingerprint(cluster), self.config_fingerprint, cluster, result, review)
            return
        refs = [doc["document_id"] for doc in (*cluster.members, *cluster.references)]
        with self.storage.connection(write=True) as connection:
            if set(refs).intersection(self.storage.deleted_refs()):
                return
            connection.execute("INSERT OR REPLACE INTO dreaming_batches VALUES (?,?,?,?,?)", (
                self.fingerprint(cluster), json.dumps(refs), result.model_dump_json(),
                json.dumps({"input_fingerprint": self.fingerprint(cluster), "output_hash": content_hash(result.model_dump()),
                            "review": review}), utc_now(),
            ))
            if not review.get("oversized"):
                for index, left in enumerate(cluster.members):
                    for right in cluster.members[index + 1:]:
                        refs = sorted((left["document_id"], right["document_id"]))
                        connection.execute("INSERT OR REPLACE INTO dreaming_pairs VALUES (?,?,?,?)",
                            (*refs, self.config_fingerprint, pair_fingerprint(left, right)))

    def _request(self, payload, *, kind, review=False, correction=""):
        purpose = "review" if review else "merge"
        schema = ReviewResult if review else BatchResult
        prompt = REVIEW_PROMPT if review else COMMON_PROMPT + (FACT_PROMPT if kind == "fact" else CASE_PROMPT)
        prompt += "\nOutput schema:\n" + json.dumps(schema.model_json_schema())
        if correction:
            prompt += "\nPrevious output was invalid. Correct this structural error: " + correction
        facts = self.models[purpose]
        output = self.output_limits[purpose]
        return IsolatedTextRequest(facts, self.scope, "memory_dreaming_" + purpose,
                                   prompt, json.dumps(payload, ensure_ascii=False),
                                   TextPolicy(output, self.thinking[purpose], self.config.request_timeout_seconds))

    async def _fits(self, payload, *, kind, review=False, correction=""):
        request = self._request(payload, kind=kind, review=review, correction=correction)
        return await self._fits_request(request, kind=kind, review=review)

    async def _fits_request(self, request: IsolatedTextRequest, *, kind, review):
        advice = await self.model.measure(request)
        if not advice.ready:
            return False
        estimated = advice.estimated_input_tokens
        key = (kind, review)
        if estimated is not None and key not in self._input_overhead:
            empty = await self.model.measure(self._request({}, kind=kind, review=review))
            self._input_overhead[key] = empty.estimated_input_tokens or 0
        return self.policy.fits(request, estimated, self._input_overhead.get(key, 0), self.config.input_tokens)

    async def _generate(self, payload, *, kind, review=False, correction=""):
        self.assert_configuration()
        if self.phase_callback is not None:
            self.phase_callback("reviewing" if review else "refining")
        request = self._request(payload, kind=kind, review=review, correction=correction)
        if not await self._fits_request(request, kind=kind, review=review):
            raise DreamingCapacityError("Complete request exceeds input budget")
        async with asyncio.timeout(self.config.request_timeout_seconds):
            response = await self.model.generate(request)
        self.usage["calls"] += 1
        self.usage["input_tokens"] += response.input_tokens
        self.usage["output_tokens"] += response.output_tokens
        self.usage["cost"] += response.cost
        if str(response.finish_reason) == "length":
            raise DreamingOutputLimitError("dreaming LLM output truncated: length; response: "
                + diagnostic_text(response.text, limit=None))
        if str(response.finish_reason) not in {"stop", "end_turn"}:
            raise RuntimeError(diagnostic_text(
                f"dreaming LLM failed: {response.finish_reason}\n{response.text}\n"
                + response.diagnostic, limit=None))
        return response.text

    async def _merge_batch(self, batch):
        payload = {"clusters": [item.payload() for item in batch]}
        error = ""
        for attempt in range(3):
            text = await self._generate(payload, kind=batch[0].kind, correction=error)
            try:
                output = BatchResult.model_validate_json(text)
                self.policy.validate_batch(batch, output.clusters)
                by_id = {item.cluster_id: item for item in output.clusters}
                break
            except ValueError as exc:
                # Only structural errors cause correction calls. Provider
                # failures use the shared LLM runtime's bounded retries.
                error = exception_reason(exc)
                if attempt == 2:
                    raise ValueError("dreaming output failed structural validation") from exc
        return by_id

    def _pending(self, clusters):
        self.assert_configuration()
        results = {}
        pending = []
        for cluster in clusters:
            cached = self._cached(cluster)
            if cached is not None:
                results[cluster.cluster_id] = cached
            elif note := self.classify(cluster):
                result = keep_result(cluster, note)
                results[cluster.cluster_id] = result
                self._save(cluster, result, {"no_changes": True})
            else:
                pending.append(cluster)
        return results, pending

    async def process(self, clusters, *, progress=None):
        results, pending = self._pending(clusters)
        retry_batches = []
        while pending or retry_batches:
            if retry_batches:
                batch = retry_batches.pop(0)
                first = batch[0]
            else:
                first = pending.pop(0)
                batch = [first]
                while pending and len(batch) < self.config.max_clusters_per_request and pending[0].kind == first.kind:
                    trial = {"clusters": [item.payload() for item in (*batch, pending[0])]}
                    if not await self._fits(trial, kind=first.kind):
                        break
                    batch.append(pending.pop(0))
            payload = {"clusters": [item.payload() for item in batch]}
            if not await self._fits(payload, kind=first.kind):
                # No truncation: preserve any oversized records as-is.
                for cluster in batch:
                    result = keep_result(cluster, "Complete group exceeds request budget")
                    results[cluster.cluster_id] = result
                    self._save(cluster, result, {"oversized": True})
                continue
            try:
                by_id = await self._merge_batch(batch)
            except DreamingCapacityError as exc:
                if len(batch) > 1:
                    middle = len(batch) // 2
                    # Keep these as explicit batches so normal packing cannot
                    # immediately join the truncated request back together.
                    retry_batches[0:0] = [batch[:middle], batch[middle:]]
                else:
                    cluster = batch[0]
                    results[cluster.cluster_id] = keep_result(cluster,
                        f"Merge capacity limit ({exc}); originals retained without a completed duplicate check")
                    # This is not a semantic KEEP decision. Do not cache it or
                    # mark its pairs checked; a later round must be able to retry.
                    if progress is not None:
                        progress(len(results), len(clusters), dict(self.usage))
                continue
            for cluster in batch:
                result = by_id[cluster.cluster_id]
                result = self.enrich(cluster, result)
                review_record = {"no_changes": True}
                if result.merges:
                    review_payload = {"input": cluster.payload(), "candidate": result.model_dump()}
                    if not await self._fits(review_payload, kind=cluster.kind, review=True):
                        result = keep_result(cluster, "Complete transformation exceeds review budget")
                        review_record = {"oversized": True}
                    else:
                        correction = ""
                        for attempt in range(3):
                            try:
                                text = await self._generate(review_payload, kind=cluster.kind, review=True, correction=correction)
                            except DreamingCapacityError as exc:
                                result = keep_result(cluster,
                                    f"Review capacity limit ({exc}); unreviewed merge discarded and originals retained")
                                review_record = None
                                break
                            try:
                                review = ReviewResult.model_validate_json(text)
                                break
                            except ValueError as exc:
                                if attempt == 2:
                                    raise ValueError("dreaming review failed structural validation") from exc
                                correction = exception_reason(exc)
                        if review_record is not None:
                            review_record = review.model_dump()
                            if not self.policy.approved(review):
                                result = keep_result(cluster, "Independent review did not confirm a faithful duplicate merge")
                if review_record is not None:
                    self._save(cluster, result, review_record)
                results[cluster.cluster_id] = result
            if progress is not None:
                progress(len(results), len(clusters), dict(self.usage))
        self.assert_configuration()
        return [results[cluster.cluster_id] for cluster in clusters]


def apply_merges(provider, clusters, results):
    """Apply reviewed replacements only to an unpublished candidate database."""
    repo = provider.repository
    documents = {doc["document_id"]: doc for cluster in clusters for doc in cluster.members}
    replacements = []
    with repo.write_transaction():
        for cluster, result in zip(clusters, results):
            validate_result(cluster, result)
            for merge in result.merges:
                sources = [documents[ref] for ref in merge.source_refs]
                for doc in sources:
                    current = repo.get_document(doc["document_id"])
                    if current is None or current["content_revision"] != doc["content_revision"]:
                        raise RuntimeError("candidate source changed or was deleted")
                first = sources[0]
                keys = {doc["canonical_key"] for doc in sources if doc.get("canonical_key")}
                fields = merge.entry.model_dump()
                payload = {"source_refs": merge.source_refs, "source_payloads": {doc["document_id"]: doc["payload"] for doc in sources}}
                if cluster.kind == "case":
                    payload["event_id"] = event_identity(first)
                request = L3CommitRequest(kind=first["document_kind"], scope=first["scope"], task_id=first["task_id"],
                    canonical_key=next(iter(keys)) if keys else None, payload=payload, **fields)
                created = _insert(provider, request, revision=max(doc["content_revision"] for doc in sources) + 1)
                for doc in sources:
                    retire_document(repo, doc, [created.document_id], reason="dreaming_duplicate_merge")
                replacements.append({"source_refs": merge.source_refs, "new_ref": created.document_id})
    return replacements
