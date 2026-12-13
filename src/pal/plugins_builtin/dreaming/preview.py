"""Private Dreaming preview. Only the read-only generation is borrowed."""
from __future__ import annotations

from contextlib import closing
from pathlib import Path
from typing import Any
from uuid import uuid4

from pal.memory.dreaming.clustering import neighborhoods
from pal.memory.dreaming.contracts import DreamingConfig
from pal.memory.dreaming.pipeline import DreamingPipeline, apply_merges
from pal.memory.persistence.atomic_json import atomic_json
from pal.memory.storage import MemoryStorage
from pal.plugins.l3.native_review_facade import open_dreaming_preview
from pal.plugins_builtin.dreaming.image import DreamingImage
from pal.shared.isolated_text import IsolatedTextModel


async def review_tree(source, binding, storage, provider, pipeline, config, *, image: DreamingImage, changes=None):
    repo = provider.repository
    merged = []
    notes = []
    documents, neighbors, checked = neighborhoods(repo, config, storage=storage, review_scope=pipeline.config_fingerprint)
    clusters = image.seed(documents, neighbors, checked, config.max_group_members)
    tree = image.level(clusters, documents.get)
    expected = {doc["document_id"] for cluster in clusters for doc in cluster.members}
    originals = expected.copy()
    level = 0
    while tree:
        batch = [node for _, nodes in tree for node in nodes]
        level += 1
        if source.committed_binding() != binding or originals.intersection(source.deleted_refs()):
            raise RuntimeError("Dreaming source changed during review")
        results = await pipeline.process(batch)
        notes.extend({"cluster_id": item.cluster_id, "level": level, "notes": item.notes} for item in results if item.notes)
        if changes is not None:
            before = {doc["document_id"]: doc for cluster in batch for doc in cluster.members}
        replacements = apply_merges(provider, batch, results, validator=pipeline.validate, writes=image.writes) if any(item.merges for item in results) else []
        merged.extend(replacements)
        for item in replacements:
            expected.difference_update(item["source_refs"])
            expected.add(item["new_ref"])
            if changes is not None:
                changes.append({"before": [before[key] for key in item["source_refs"]], "after": repo.get_document(item["new_ref"])})
        tree = image.level(clusters, repo.get_document, tree, replacements)
    if (expected != {row["document_id"] for row in repo.list_projection_rows()}
            or source.committed_binding() != binding or originals.intersection(source.deleted_refs())):
        raise RuntimeError("Dreaming review coverage or source changed")
    pipeline.assert_configuration()
    return clusters, merged, notes


async def preview(root: Path, config: DreamingConfig, model: IsolatedTextModel, session: str, *,
                  image: DreamingImage, preview_id: str | None = None) -> dict[str, Any]:
    source = MemoryStorage(root, read_only=True)
    binding = source.committed_binding()
    if binding[1] != "sqlite_vec_l3":
        raise RuntimeError("Dreaming provider changed before preview")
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
    with closing(source.open(binding[0], read_only=True)) as reader:
        if source.committed_binding() != binding:
            raise RuntimeError("Dreaming source changed before snapshot")
        source.snapshot(reader, snapshot)
    storage.migrate(snapshot)
    storage.inherit_deletions(source)
    pipeline = DreamingPipeline(model=model, config=config, storage=storage, session=session,
                                validator=image.validate, classifier=image.classify, enrich=image.enrich, cache=image)
    changes = []
    with closing(open_dreaming_preview(storage)) as provider:
        repo = provider.repository
        storage.purge_forgotten(repo, storage.deleted_refs())
        clusters, _, notes = await review_tree(source, binding, storage, provider, pipeline, config, image=image, changes=changes)
    report = {"outcome": "preview" if changes else "no_changes", "processed_groups": len(clusters),
              "merged_groups": len(changes), "notes": notes, "usage": pipeline.usage,
              "endpoints": pipeline.endpoints, "config_fingerprint": pipeline.config_fingerprint}
    result = {"dry_run": True, "run_id": run_id, "source_generation": binding[0], "report": report,
              "report_path": str(storage.root / "report.json"), "comparison_path": str(storage.root / "comparison.json")}
    atomic_json(storage.root / "comparison.json", {"run_id": run_id, "generation_id": binding[0],
                                                  "outcome": report["outcome"], "changes": changes})
    atomic_json(storage.root / "report.json", result)
    return result
