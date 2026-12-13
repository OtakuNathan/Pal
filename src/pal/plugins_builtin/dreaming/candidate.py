"""Prepare a private generation for native review. Only the resident can publish."""
from __future__ import annotations

from contextlib import closing
from dataclasses import dataclass
import json
from pathlib import Path

from pal.memory.dreaming.catalog import DreamingCatalog, ReviewAttempt
from pal.memory.dreaming.contracts import DreamingConfig
from pal.plugins_builtin.dreaming.batch import NativePipeline
from pal.memory.storage import MemoryStorage
from pal.plugins.l3.native_review_facade import EmbeddingValues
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
    pipeline = NativePipeline(model=model, config=config, storage=storage, session=session, image=image)
    binding = (source, "sqlite_vec_l3")
    diagnostics = []
    if storage.committed_binding() != binding:
        raise RuntimeError("Dreaming source binding unavailable")
    generation, captured = await image.reserve(root, source)
    before, cursor = await image.evidence(root, generation)
    if captured != cursor:
        raise RuntimeError("Dreaming snapshot cursor changed")
    # Keep the existing collection fence while the isolated model awaits a reply.
    # The SQLite image owns the embedding configuration and every candidate write.
    with closing(storage.open(generation, read_only=True)):
        if storage.committed_binding() != binding or storage.is_published(generation):
            raise RuntimeError("Dreaming candidate binding changed")
        diagnostic = await image.refresh(root, generation, embedding, bind=True)
        if diagnostic is not None:
            diagnostics.append(diagnostic)
        clusters, replacements, notes, documents = await review_tree(storage, binding, storage, generation, pipeline, config, image=image)
        report = dict(outcome="merged" if replacements else "no_changes", processed_groups=len(clusters),
                      merged_groups=len(replacements), notes=notes, usage=pipeline.usage, endpoints=pipeline.endpoints,
                      config_fingerprint=pipeline.config_fingerprint, preparation_diagnostics=diagnostics,
                      input_records=sum(len(group.members) for group in clusters), groups=len(clusters))
        if replacements:
            await image.verify(root, generation, embedding, documents)
            report.update(replacements=replacements, generation_id=generation, review_attempt=attempt.updated_at)
        pipeline.assert_configuration()
        raw = json.dumps(report, allow_nan=False)
        receipt = None
        if replacements:
            after, _ = await image.evidence(root, generation)
            receipt = ReviewedGeneration(attempt.run_id, source, generation, raw, before, after, cursor)
    observed = await image.evidence(root, source)
    if storage.committed_binding() != binding or observed != (before, cursor):
        raise RuntimeError("Dreaming source changed before handoff")
    if receipt is None:
        with closing(storage.open(source, read_only=True)) as reader:
            storage.flush_revisions(reader)
    catalog.record_review(attempt, raw)
    return receipt
