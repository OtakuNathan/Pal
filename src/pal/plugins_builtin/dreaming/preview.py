"""Private Dreaming preview. Only the read-only generation is borrowed."""
from __future__ import annotations

from contextlib import closing
from pathlib import Path
from typing import Any
from uuid import uuid4

from pal.memory.dreaming.contracts import DreamingConfig
from pal.plugins_builtin.dreaming.batch import NativePipeline
from pal.memory.persistence.atomic_json import atomic_json
from pal.memory.storage import MemoryStorage
from pal.plugins_builtin.dreaming.image import DreamingImage
from pal.shared.isolated_text import IsolatedTextModel


async def review_tree(root, source_id, storage, generation, pipeline, config, *, image: DreamingImage, changes=None):
    merged = []
    notes = []
    documents = image.snapshot(storage.root.parent, generation)
    clusters = image.discover(storage, generation, documents, config, pipeline.config_fingerprint)
    tree = image.level(clusters, documents.get)
    expected = {doc["document_id"] for cluster in clusters for doc in cluster.members}
    originals = frozenset(expected)
    level = 0
    while tree:
        batch = [node for _, nodes in tree for node in nodes]
        level += 1
        await image.source_guard(root, source_id, refs=originals)
        results = await pipeline.process(batch)
        notes.extend({"cluster_id": item.cluster_id, "level": level, "notes": item.notes} for item in results if item.notes)
        if changes is not None:
            before = {doc["document_id"]: doc for cluster in batch for doc in cluster.members}
        replacements = (image.merge(storage.root.parent, generation, batch, results)
                        if any(item.merges for item in results) else [])
        if replacements:
            documents = image.snapshot(storage.root.parent, generation)
        merged.extend(replacements)
        for item in replacements:
            expected.difference_update(item["source_refs"])
            expected.add(item["new_ref"])
            if changes is not None:
                changes.append({"before": [before[key] for key in item["source_refs"]], "after": documents[item["new_ref"]]})
        tree = image.level(clusters, documents.get, tree, replacements)
    await image.source_guard(root, source_id, refs=originals)
    if expected != set(documents):
        raise RuntimeError("Dreaming review coverage changed")
    pipeline.assert_configuration()
    return clusters, merged, notes, documents


async def preview(root: Path, config: DreamingConfig, model: IsolatedTextModel, session: str, *,
                  image: DreamingImage, preview_id: str | None = None) -> dict[str, Any]:
    source = MemoryStorage(root, read_only=True)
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
    storage = MemoryStorage(target)
    storage.deletion_source = source
    storage.initialize()
    snapshot = storage.root / "source.sqlite3"
    await image.source_guard(root, source_id)
    await image.preview_snapshot(root, source_id, run_id)
    storage.migrate(snapshot)
    storage.inherit_deletions(source)
    pipeline = NativePipeline(model=model, config=config, storage=storage, session=session, image=image)
    changes = []
    generation, _ = await image.reserve(target, await image.source_guard(target))
    with closing(storage.open(generation)) as repo:
        storage.purge_forgotten(repo, storage.deleted_refs())
        clusters, _, notes, _ = await review_tree(root, source_id, storage, generation, pipeline, config, image=image, changes=changes)
    report = {"outcome": "preview" if changes else "no_changes", "processed_groups": len(clusters),
              "merged_groups": len(changes), "notes": notes, "usage": pipeline.usage,
              "endpoints": pipeline.endpoints, "config_fingerprint": pipeline.config_fingerprint}
    result = {"dry_run": True, "run_id": run_id, "source_generation": source_id, "report": report,
              "report_path": str(storage.root / "report.json"), "comparison_path": str(storage.root / "comparison.json")}
    atomic_json(storage.root / "comparison.json", {"run_id": run_id, "generation_id": source_id,
                                                  "outcome": report["outcome"], "changes": changes})
    atomic_json(storage.root / "report.json", result)
    return result
