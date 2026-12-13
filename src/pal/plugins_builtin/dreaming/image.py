"""The service generation owns one independently releasable Dreaming image."""
from collections.abc import AsyncIterator, Callable
from contextlib import asynccontextmanager
from dataclasses import asdict, dataclass
from pathlib import Path
from uuid import uuid4
from importlib.util import module_from_spec, spec_from_file_location
import json

from pal.foundation import utc_now
from pal.foundation.workers import run_worker
from pal.memory.contracts import L3CommitRequest
from pal.memory.dreaming.catalog import ReviewAttempt
from pal.memory.dreaming.clustering import Cluster
from pal.memory.dreaming.contracts import (
    BatchResult, ClusterResult, ReviewResult, COMMON_PROMPT, FACT_PROMPT, CASE_PROMPT, REVIEW_PROMPT,
)
from pal.native_launch import installed_executable
from pal.shared.isolated_text import IsolatedTextRequest, TextEndpoint
from pal.shared.text_search import archive_terms_facet, normalize_search_text


@dataclass(frozen=True, slots=True)
class Workspace:
    """Only paths cross the Python model adapter. Native owns database access."""
    root: Path
    deletion_source: "Workspace | None" = None
    read_only: bool = False

    @property
    def catalog_path(self) -> Path:
        return self.root / "archive.sqlite3"


class DreamingImage:
    def __init__(self) -> None:
        image = installed_executable().parent.parent / "lib/pal-native/_pal_dreaming.so"
        if image.is_symlink() or image.parent.is_symlink() or image.parent.parent.is_symlink() or not image.is_file():
            raise ImportError("Missing installed Dreaming loader")
        spec = spec_from_file_location("_pal_dreaming", image)
        if spec is None or spec.loader is None:
            raise ImportError("Cannot load Dreaming loader")
        module = module_from_spec(spec)
        spec.loader.exec_module(module)
        self._invoke = module.open_image()

    def close(self) -> None:
        self._invoke(0, "")

    def profile(self, models: dict[str, TextEndpoint], config, session: str) -> dict:
        def canonical(value):
            return json.dumps(value, sort_keys=True, ensure_ascii=False, separators=(",", ":"), allow_nan=False)

        request = {
            "config": canonical(asdict(config)), "session": session,
            "models": canonical({name: json.loads(model.configuration_json) for name, model in models.items()}),
            "routes": {name: dict(id=model.endpoint_id, levels=model.thinking_levels, limit=model.max_output_tokens)
                       for name, model in models.items()},
            "prompts": [COMMON_PROMPT, FACT_PROMPT, CASE_PROMPT, REVIEW_PROMPT],
            "schemas": [json.dumps(schema.model_json_schema()) for schema in (BatchResult, ReviewResult)],
        }
        return json.loads(self._invoke(33, json.dumps(request, ensure_ascii=False, allow_nan=False)))

    def completion(self, usage, response) -> dict:
        delta = dict(input_tokens=response.input_tokens, output_tokens=response.output_tokens, cost=response.cost)
        return json.loads(self._invoke(34, json.dumps(dict(usage=usage, delta=delta, finish=str(response.finish_reason)),
                                                     allow_nan=False)))

    @staticmethod
    def _documents(documents) -> list[dict]:
        # Preserve arbitrary payload numbers across the JSON ABI.
        return [dict(doc, payload={k: json.dumps(v, ensure_ascii=False, allow_nan=False)
                                   for k, v in (doc.get("payload") or {}).items()}) for doc in documents]

    def project_documents(self, documents) -> list[dict]:
        rows = self._documents(documents)
        return json.loads(self._invoke(36, json.dumps(rows, ensure_ascii=False, allow_nan=False)))

    def project_clusters(self, clusters, scope: str) -> list[tuple[dict, str]]:
        groups = [[row.cluster_id, row.kind, self._documents(row.members), self._documents(row.references)]
                  for row in clusters]
        inputs = json.loads(self._invoke(38, json.dumps(groups, ensure_ascii=False, allow_nan=False)))
        canonical = [json.dumps(row, sort_keys=True, ensure_ascii=False, separators=(",", ":"), allow_nan=False)
                     for row in inputs]
        request = json.dumps(dict(scope=scope, inputs=canonical), ensure_ascii=False)
        keys = json.loads(self._invoke(37, request))
        return list(zip(inputs, keys, strict=True))

    def pending(self, storage, keyed_clusters):
        rows = [dict(key=key, cluster=self._group(cluster, None)["cluster"]) for key, cluster in keyed_clusters]
        request = json.dumps(dict(path=str(storage.catalog_path), rows=rows), ensure_ascii=False, allow_nan=False)
        return json.loads(self._invoke(35, request))

    def endpoint_policy(self, facts: TextEndpoint, output: int) -> tuple[str | None, int]:
        request = {"levels": facts.thinking_levels, "output": output, "limit": facts.max_output_tokens}
        plan = json.loads(self._invoke(18, json.dumps(request)))
        return plan["thinking"], plan["output"]

    def fits(self, request: IsolatedTextRequest, estimated: int | None, overhead: int | None, limit: int,
             *, ready: bool = True) -> bool | None:
        facts = {"ready": ready, "input": limit, "output": request.policy.max_output_tokens, "estimated": estimated,
                 "overhead": overhead, "user": len(request.user), "system": len(request.system)}
        return json.loads(self._invoke(19, json.dumps(facts)))

    def sources(self, batch: list[Cluster]) -> list[dict]:
        return [self._group(item, None)["cluster"] for item in batch]

    def validate_batch(self, batch: list[Cluster], results: list[ClusterResult]) -> None:
        request = {"clusters": self.sources(batch),
                   "results": [item.model_dump() for item in results]}
        self._invoke(20, json.dumps(request, ensure_ascii=False, allow_nan=False))

    def approved(self, review: ReviewResult) -> bool:
        return json.loads(self._invoke(21, review.model_dump_json()))

    def open_plan(self):
        return self._invoke(22, "")

    def validate(self, cluster: Cluster, result: ClusterResult) -> None:
        self._invoke(1, self._request(cluster, result))

    def classify(self, cluster: Cluster) -> str:
        return self._invoke(2, self._request(cluster, None))

    @staticmethod
    def _group(cluster: Cluster, result: ClusterResult | None) -> dict:
        return {"cluster": {"cluster_id": cluster.cluster_id, "kind": cluster.kind, "members": cluster.members},
                "result": result.model_dump() if result else None}

    def _request(self, cluster: Cluster, result: ClusterResult | None) -> str:
        return json.dumps(self._group(cluster, result), ensure_ascii=False, allow_nan=False)

    def seed(self, documents, neighbors, checked, limit: int) -> list[Cluster]:
        rows = {ref: [doc["document_kind"], int(doc.get("use_count") or 0),
                      [[other, checked(ref, other)] for other in neighbors[ref]]]
                for ref, doc in documents.items()}
        request = json.dumps({"rows": rows, "limit": limit}, ensure_ascii=False, allow_nan=False)
        return self._groups(documents, self._invoke(3, request))

    @staticmethod
    def _groups(documents, response):
        return [Cluster(name, kind, tuple(documents[key] for key in members),
                        tuple(documents[key] for key in references))
                for name, kind, members, references in json.loads(response)]

    def frontier(self, clusters: list[Cluster], documents: dict, *, preview: bool, prior=None,
                 results=(), replacements=()) -> tuple[dict, list[Cluster]]:
        roots = ([[group.kind, [doc["document_id"] for doc in group.members]] for group in clusters]
                 if prior is None else [group.kind for group in clusters])
        payload = {"frame": prior, "roots": roots, "after": list(documents),
                   "results": [[row.cluster_id, row.notes, [merge.source_refs for merge in row.merges]]
                               for row in results], "writes": replacements, "preview": preview}
        frame = json.loads(self._invoke(32, json.dumps(payload, ensure_ascii=False, allow_nan=False)))
        batch = [Cluster(name, clusters[index].kind, tuple(documents[ref] for ref in refs), clusters[index].references)
                 for index, nodes in frame["nodes"] for name, refs in nodes]
        return frame, batch

    def finish_review(self, frame, originals, documents, *, usage, endpoints, config_fingerprint,
                      review=None) -> tuple[bool, dict]:
        request = dict(frame=frame, originals=list(originals), documents=list(documents), usage=usage,
                       endpoints=endpoints, config_fingerprint=config_fingerprint, review=review)
        receipt = json.loads(self._invoke(39, json.dumps(request, ensure_ascii=False, allow_nan=False)))
        return receipt["publish"], receipt["report"]

    def enrich(self, cluster: Cluster, result: ClusterResult) -> ClusterResult:
        return ClusterResult.model_validate_json(self._invoke(5, self._request(cluster, result)))

    def writes(self, cluster: Cluster, result: ClusterResult) -> list[tuple[L3CommitRequest, int]]:
        plan = json.loads(self._invoke(6, self._request(cluster, result)))
        return [(L3CommitRequest(**item["request"]), item["revision"]) for item in plan]

    def lookup(self, storage, key: str, cluster: Cluster) -> ClusterResult | None:
        record = self._invoke(7, json.dumps({"path": str(storage.catalog_path), "key": key}))
        if not record:
            return None
        result = ClusterResult.model_validate_json(record)
        self.validate(cluster, result)
        return result

    def save(self, storage, key: str, scope: str, cluster: Cluster, result: ClusterResult, review: dict) -> bool:
        if storage.read_only:
            raise PermissionError("memory catalog is read-only")
        self.validate(cluster, result)
        source = storage.deletion_source
        # Keep the legacy byte spelling of floating-point values in pair fingerprints.
        members = {doc["document_id"]: json.dumps(doc, ensure_ascii=False, sort_keys=True,
                                                  separators=(",", ":"), allow_nan=False)
                   for doc in self.project_documents(cluster.members)}
        request = {"path": str(storage.catalog_path), "source": str(source.catalog_path) if source else None,
                   "key": key, "scope": scope, "time": utc_now(), "members": members,
                   "refs": [doc["document_id"] for doc in (*cluster.members, *cluster.references)],
                   "result": result.model_dump(), "review": review}
        receipt = self._invoke(8, json.dumps(request, ensure_ascii=False, allow_nan=False))
        if receipt not in ("saved", "deleted"):
            raise RuntimeError("Unknown Dreaming review cache receipt")
        return receipt == "saved"

    def discover(self, storage, generation: str, documents: dict, config, scope: str):
        if storage.read_only:
            raise PermissionError("memory catalog is read-only")
        texts = [doc["search_text"] for doc in documents.values()]
        terms = json.loads(archive_terms_facet(json.dumps(texts, ensure_ascii=False)))
        rows = {}
        projected = self.project_documents(documents.values())
        for (ref, doc), tokens, body in zip(documents.items(), terms, projected, strict=True):
            semantic = json.dumps(body, sort_keys=True, ensure_ascii=False,
                                  allow_nan=False, separators=(",", ":"))
            rows[ref] = [[doc["document_kind"], doc["scope"], doc.get("task_id")],
                         doc.get("canonical_key") or None, int(doc.get("use_count") or 0), semantic, tokens]
        request = {"path": str(storage.catalog_path), "generation": generation,
                   "scope": scope, "limit": config.max_group_members, "neighbors": config.neighbors, "rows": rows}
        response = self._invoke(9, json.dumps(request, ensure_ascii=False, allow_nan=False))
        return self._groups(documents, response)

    def catalogue(self, path: Path, op: str, **payload):
        request = {"path": str(path), "op": op, **payload}
        return json.loads(self._invoke(31, json.dumps(request, allow_nan=False)))

    def scheduled(self, path: Path, run_id: str) -> ReviewAttempt:
        args = {"path": str(path), "attempt": {"run_id": run_id}}
        return ReviewAttempt(*json.loads(self._invoke(10, json.dumps(args))))

    def record(self, path: Path, target: ReviewAttempt, raw: str) -> None:
        args = {"path": str(path), "attempt": asdict(target), "report": raw, "time": utc_now()}
        if self._invoke(11, json.dumps(args)) not in ("completed", "publishing"):
            raise RuntimeError("Unknown Dreaming handoff receipt")

    def reject(self, path: Path, target: ReviewAttempt | None, error: str, publication: bool) -> tuple[str, str] | None:
        args = {"path": str(path), "attempt": asdict(target) if target else None,
                "error": error, "publication": publication, "time": utc_now()}
        receipt = self._invoke(12, json.dumps(args))
        if not receipt:
            return None
        run_id, raw = json.loads(receipt)
        return run_id, raw

    async def refresh(self, root: Path, generation: str, embedding: tuple, *, bind: bool = False) -> dict | None:
        request = json.dumps({"root": str(root), "generation": generation, "embedding": embedding, "bind": bind}, allow_nan=False)
        receipt = await run_worker(lambda: self._invoke(13, request))
        return json.loads(receipt) if receipt else None

    def merge(self, root: Path, generation: str, clusters, results) -> list[dict]:
        batches = [self._group(cluster, result)
                   for cluster, result in zip(clusters, results, strict=True)]
        texts = list(dict.fromkeys(normalize_search_text(value)
                                  for result in results for merge in result.merges
                                  for value in (merge.entry.title, merge.entry.summary, merge.entry.search_text)))
        terms = json.loads(archive_terms_facet(json.dumps(texts, ensure_ascii=False)))
        request = {"root": str(root), "generation": generation, "batches": batches,
                   "terms": dict(zip(texts, terms, strict=True))}
        return json.loads(self._invoke(14, json.dumps(request, ensure_ascii=False, allow_nan=False)))

    @asynccontextmanager
    async def pin_candidate(self, root: Path, source: str, candidate: str) -> AsyncIterator[None]:
        request = json.dumps({"root": str(root), "expected": source, "candidate": candidate, "refs": []})
        close: Callable[[], None] | None = None

        def acquire() -> None:
            nonlocal close
            close = self._invoke(30, request)

        # run_worker joins the acquisition even if cancellation wins the race.
        try:
            await run_worker(acquire)
            yield
        finally:
            if close is not None:
                close()

    async def source_guard(self, root: Path, expected: str = "", *, candidate: str = "",
                           refs: frozenset[str] = frozenset()) -> str:
        request = json.dumps({"root": str(root), "expected": expected, "candidate": candidate, "refs": sorted(refs)})
        return await run_worker(lambda: self._invoke(26, request))

    async def flush_revisions(self, root: Path, source: str) -> None:
        def project() -> None:
            request = {"root": str(root), "source": source}
            plan = json.loads(self._invoke(27, json.dumps(request)))
            texts = plan["texts"]
            terms = json.loads(archive_terms_facet(json.dumps(texts, ensure_ascii=False))) if texts else []
            request.update(time=utc_now(), fingerprint=plan["fingerprint"], terms=dict(zip(texts, terms, strict=True)))
            self._invoke(28, json.dumps(request, ensure_ascii=False))
        await run_worker(project)

    async def reserve(self, root: Path, source: str) -> tuple[str, int]:
        candidate = "gen_" + uuid4().hex
        request = json.dumps({"root": str(root), "source": source, "candidate": candidate, "time": utc_now()})
        receipt = json.loads(await run_worker(lambda: self._invoke(23, request)))
        return candidate, receipt["cursor"]

    async def evidence(self, root: Path, generation: str) -> tuple[str, int]:
        request = json.dumps({"root": str(root), "source": generation})
        receipt = json.loads(await run_worker(lambda: self._invoke(24, request)))
        return receipt["digest"], receipt["cursor"]

    async def preview_candidate(self, root: Path, source: str, key: str) -> str:
        request = json.dumps({"root": str(root), "source": source, "preview": key, "time": utc_now()})
        return await run_worker(lambda: self._invoke(29, request))

    def snapshot(self, root: Path, generation: str) -> dict:
        return json.loads(self._invoke(15, json.dumps({"root": str(root), "generation": generation})))

    async def verify(self, root: Path, generation: str, embedding: tuple, documents: dict) -> None:
        args = {"root": str(root), "generation": generation, "embedding": embedding,
                "expected": list(documents)}
        self._invoke(16, json.dumps(args, allow_nan=False))
        diagnostic = await self.refresh(root, generation, embedding)
        if diagnostic is not None:
            raise RuntimeError("candidate embedding preparation failed: " +
                               str(diagnostic.get("last_embedding_error") or "no progress"))
        texts = list(dict.fromkeys(doc["search_text"] for doc in documents.values()))
        terms = json.loads(archive_terms_facet(json.dumps(texts, ensure_ascii=False)))
        args["terms"] = dict(zip(texts, terms, strict=True))
        self._invoke(17, json.dumps(args, ensure_ascii=False, allow_nan=False))
