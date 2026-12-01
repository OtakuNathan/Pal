#!/usr/bin/env python3
"""Explicit offline import/export of the resident recovery point (no service restart)."""
from __future__ import annotations

import argparse
from pathlib import Path

from pal.memory.persistence.checkpoint import ResidentCheckpointStore, ResidentCheckpointError
from pal.memory.persistence.journal import LegacyResidentJournalStore, open_resident_journal
from pal.memory.persistence.journal_fence import HEAD_NAME, entry_exists, journal_fence, mapped_present
from pal.memory.persistence.mapped_journal import MappedJournalStore


def import_legacy(root: Path) -> int:
    with journal_fence(root, write=True) as directory:
        if entry_exists(directory, HEAD_NAME):
            raise ResidentCheckpointError("mapped recovery point already exists")
        source = LegacyResidentJournalStore(root, read_only=True)._read_locked()
        if source is None:
            raise ResidentCheckpointError("no legacy recovery point to import")
        target = MappedJournalStore(root)
        target.import_locked(directory, source)
        if target._read_locked(directory) != source:
            raise ResidentCheckpointError("mapped import verification mismatch")
        return source["sequence"]


def export_legacy(root: Path, destination: Path) -> int:
    if root.resolve() == destination.resolve():
        raise ResidentCheckpointError("legacy export requires a distinct destination")
    source = open_resident_journal(root, read_only=True).read()
    if source is None:
        raise ResidentCheckpointError("no recovery point to export")
    with journal_fence(destination, write=True) as directory:
        if mapped_present(directory) or any(entry_exists(directory, name) for name in ("resident_checkpoint.json", "resident_journal.jsonl")):
            raise ResidentCheckpointError("export destination already has resident state")
        target = ResidentCheckpointStore(destination, key_root=root)
        target._publish_locked(source)
        if target._read_locked() != source:
            raise ResidentCheckpointError("legacy export verification mismatch")
    return source["sequence"]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    imp = commands.add_parser("import-v1")
    imp.add_argument("runtime", type=Path)
    exp = commands.add_parser("export-v1")
    exp.add_argument("runtime", type=Path)
    exp.add_argument("destination", type=Path)
    args = parser.parse_args()
    sequence = import_legacy(args.runtime) if args.command == "import-v1" else export_legacy(args.runtime, args.destination)
    print(f"Verified resident recovery sequence {sequence}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
