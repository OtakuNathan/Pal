"""Prepare a private generation for native review. Only the resident can publish."""
from __future__ import annotations

from contextlib import closing
from dataclasses import dataclass
import json
from pathlib import Path

from pal.memory import change_capture
from pal.memory.dreaming.catalog import DreamingCatalog, ReviewAttempt
from pal.memory.dreaming.contracts import DreamingConfig
from pal.memory.dreaming.pipeline import DreamingPipeline
from pal.memory.dreaming.verification import queue_missing, verify_indexes
from pal.memory.storage import MemoryStorage
from pal.plugins.l3.native_review_facade import EmbeddingValues, open_dreaming_candidate
from pal.plugins_builtin.dreaming.preview import review_tree
from pal.plugins_builtin.dreaming.image import DreamingImage
from pal.shared.isolated_text import IsolatedTextModel


@dataclass(frozen=True, slots=True)
class ReviewedGeneration:
    run: str
    source: str
    candidate: str
    report: str
    before: str
    after: str
    cursor: int


async def prepare(root: Path, run_id: str, model: IsolatedTextModel, session: str,
                  embedding: EmbeddingValues, *, image: DreamingImage, expected: tuple[str, str] | None = None) -> ReviewedGeneration | None:
    """The caller holds exclusive maintenance admission until the resident settles."""
    catalog = DreamingCatalog(root, attempts=image)
    attempt = catalog.scheduled_input(run_id)
    if expected is not None and (attempt.source, attempt.updated_at) != expected:
        raise RuntimeError("Dreaming reservation changed")
    try:
        return await _review(root, attempt, model, session, embedding, catalog, image)
    except BaseException as exc:
        catalog.preparation_failed(attempt, exc)
        raise


async def _review(root: Path, attempt: ReviewAttempt, model: IsolatedTextModel, session: str, embedding: EmbeddingValues,
                  catalog: DreamingCatalog, image: DreamingImage) -> ReviewedGeneration | None:
    source = attempt.source
    config = DreamingConfig(**json.loads(attempt.captured))
    storage = MemoryStorage(root)
    pipeline = DreamingPipeline(model=model, config=config, storage=storage, session=session,
                                validator=image.validate, classifier=image.classify, enrich=image.enrich, cache=image)
    binding = (source, "sqlite_vec_l3")
    diagnostics = []
    with closing(open_dreaming_candidate(storage, source, embedding)) as provider:
        repo = provider.repository
        # Both facts refer to the same backup, never to separate reads of a moving head.
        connection = repo.database.connection()
        before = change_capture.content_digest(connection)
        cursor = change_capture.cursor(connection)
        if repo.list_pending_embeddings(limit=1):
            diagnostic = await image.refresh(root, repo.generation_id, embedding)
            if diagnostic is not None:
                diagnostics.append(diagnostic)
        clusters, replacements, notes = await review_tree(storage, binding, storage, provider, pipeline, config, image=image)
        report = dict(outcome="merged" if replacements else "no_changes", processed_groups=len(clusters),
                      merged_groups=len(replacements), notes=notes, usage=pipeline.usage, endpoints=pipeline.endpoints,
                      config_fingerprint=pipeline.config_fingerprint, preparation_diagnostics=diagnostics,
                      input_records=sum(len(group.members) for group in clusters), groups=len(clusters))
        if replacements:
            actual = queue_missing(storage, provider, clusters, replacements)
            diagnostic = await image.refresh(root, repo.generation_id, embedding)
            if diagnostic is not None:
                raise RuntimeError("candidate embedding preparation failed: " +
                                   str(diagnostic.get("last_embedding_error") or "no progress"))
            verify_indexes(storage, provider, actual)
            report.update(replacements=replacements, generation_id=repo.generation_id, review_attempt=attempt.updated_at)
        pipeline.assert_configuration()
        raw = json.dumps(report, allow_nan=False)
        receipt = ReviewedGeneration(attempt.run_id, source, repo.generation_id, raw, before,
                                     change_capture.content_digest(connection), cursor) if replacements else None
    with closing(storage.open(source, read_only=True)) as reader:
        current = reader.database.connection()
        if change_capture.cursor(current) != cursor or change_capture.content_digest(current) != before:
            raise RuntimeError("Dreaming source changed before handoff")
        if receipt is None:
            storage.flush_revisions(reader)
    catalog.record_review(attempt, raw)
    return receipt
