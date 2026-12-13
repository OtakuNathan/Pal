"""Private Dreaming preview. Only the read-only generation is borrowed."""
from __future__ import annotations

from pathlib import Path
from typing import Any
from uuid import uuid4

from pal.memory.dreaming.contracts import DreamingConfig
from pal.plugins_builtin.dreaming.batch import NativePipeline
from pal.memory.persistence.atomic_json import atomic_json
from pal.plugins_builtin.dreaming.image import DreamingImage, Workspace
from pal.shared.isolated_text import IsolatedTextModel


async def review_tree(root, source_id, storage, generation, pipeline, config, *, image: DreamingImage, changes=None,
                      review=None):
    documents = image.snapshot(storage.root.parent, generation)
    clusters = image.discover(storage, generation, documents, config, pipeline.config_fingerprint)
    originals = frozenset(documents)
    previewing = changes is not None
    if previewing != (review is None):
        raise ValueError("Dreaming requires exactly one preview or review destination")
    frame, batch = image.frontier(clusters, documents, preview=previewing)
    while batch:
        await image.source_guard(root, source_id, refs=originals)
        results = await pipeline.process(batch)
        replacements = (image.merge(storage.root.parent, generation, batch, results)
                        if any(item.merges for item in results) else [])
        before = documents if changes is not None else None
        if replacements:
            documents = image.snapshot(storage.root.parent, generation)
        frame, batch = image.frontier(clusters, documents, preview=previewing, prior=frame,
                                      results=results, replacements=replacements)
        if changes is not None and before is not None:
            for item in replacements:
                changes.append({"before": [before[key] for key in item["source_refs"]], "after": documents[item["new_ref"]]})
        del before
    await image.source_guard(root, source_id, refs=originals)
    pipeline.assert_configuration()
    publish, report = image.finish_review(
        frame, originals, documents, usage=pipeline.usage, endpoints=pipeline.endpoints,
        config_fingerprint=pipeline.config_fingerprint, review=review,
    )
    return publish, report, documents


async def preview(root: Path, config: DreamingConfig, model: IsolatedTextModel, session: str, *,
                  image: DreamingImage, preview_id: str | None = None) -> dict[str, Any]:
    source = Workspace(root / "memory", read_only=True)
    source_id = await image.source_guard(root)
    directory = source.root / "dry_runs"
    directory.mkdir(mode=0o700, exist_ok=True)
    if directory.is_symlink():
        raise RuntimeError("invalid Dreaming preview directory")
    run_id = uuid4().hex if preview_id is None else preview_id
    if len(run_id) != 32 or any(c not in "0123456789abcdef" for c in run_id):
        raise ValueError("invalid preview identity")
    target = directory / run_id
    target.mkdir(mode=0o700)
    storage = Workspace(target / "memory", deletion_source=source)
    await image.source_guard(root, source_id)
    generation = await image.preview_candidate(root, source_id, run_id)
    pipeline = NativePipeline(model=model, config=config, storage=storage, session=session, image=image)
    changes = []
    _, report, _ = await review_tree(root, source_id, storage, generation, pipeline, config, image=image, changes=changes)
    result = {"dry_run": True, "run_id": run_id, "source_generation": source_id, "report": report,
              "report_path": str(storage.root / "report.json"), "comparison_path": str(storage.root / "comparison.json")}
    atomic_json(storage.root / "comparison.json", {"run_id": run_id, "generation_id": source_id,
                                                  "outcome": report["outcome"], "changes": changes})
    atomic_json(storage.root / "report.json", result)
    return result
