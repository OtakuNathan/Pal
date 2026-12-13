"""Private physical provider using a different bounded index representation."""
from contextlib import closing
import json
from pathlib import Path
import sqlite3
import time

from pal.memory.storage import MemoryStorage


def review_binding_facet(root, provider, generation):
    storage = MemoryStorage(Path(root), read_only=True)
    if provider != "fixture-alternate":
        return 1, provider, generation, "", False, "Fixture binding changed"
    if not generation:
        root = Path(root)
        if storage.committed_binding()[1] == provider:
            return 1, provider, "", "", False, "Fixture is already selected"
        with (root / "fixture-mount-observations").open("a") as log:
            log.write("unbound\n")
        if (root / "fixture-hold-mount").exists():
            (root / "fixture-entered-mount").touch()
            deadline = time.monotonic() + 20
            while not (root / "fixture-release-mount").exists():
                if time.monotonic() >= deadline:
                    return 1, provider, "", "", False, "Fixture mount timed out"
                time.sleep(.01)
        if (root / "fixture-refuse-mount").exists():
            return 1, provider, "", "", False, "Fixture attachment refused"
        if (root / "fixture-false-ready").exists():
            return 0, provider, "", "", True, ""
        if (root / "fixture-change-mount-binding").exists():
            with MemoryStorage(root).connection(write=True) as db:
                db.execute("UPDATE generation_bindings SET provider_id=? WHERE generation_id='initial'", (provider,))
        return 0, provider, "", "", False, ""
    if storage.committed_binding() != (generation, provider):
        return 1, provider, generation, "", False, "Fixture binding changed"
    with closing(sqlite3.connect(storage.path(generation).as_uri() + "?mode=ro", uri=True)) as db:
        db.execute("SELECT 1 FROM memory_facts LIMIT 0").fetchall()
    if (Path(root) / "fixture-bad-binding-proof").exists():
        return 0, provider, generation, "wrong-generation", True, ""
    if (Path(root) / "fixture-change-physical-binding").exists():
        with MemoryStorage(Path(root)).connection(write=True) as db:
            db.execute("UPDATE generation_bindings SET provider_id='sqlite_vec_l3' WHERE generation_id=?", (generation,))
    return 0, provider, generation, generation, True, ""


def review_facet(root, generation, request, embedding_values):
    return 2, "", "", "", "", "Fixture does not admit proposals"


def _index(root, generation, request, *, swap):
    provider, limit, _retry = request
    storage = MemoryStorage(Path(root))
    if provider != "fixture-alternate" or storage.committed_binding() != (generation, provider):
        return 1, provider, "", "Fixture binding changed"
    profile = storage.generation_profile(generation)
    if swap and limit == 0:
        return 0, provider, json.dumps({"profile": profile}), ""
    # This is a real local physical index effect, not an acknowledgement
    # of work the worker has not performed. Its data is intentionally not
    # the built-in provider's memory_embeddings representation.
    with closing(sqlite3.connect(storage.path(generation))) as db, db:
        ids = db.execute("SELECT id FROM fixture_index WHERE ready=0 ORDER BY id LIMIT ?", (limit,)).fetchall()
        db.executemany("UPDATE fixture_index SET ready=1 WHERE id=? AND ready=0", ids)
        pending = db.execute("SELECT count(*) FROM fixture_index WHERE ready=0").fetchone()[0]
    if swap:
        state = {"profile": profile, "pending": pending, "refreshed": len(ids), "error": "", "read_only": False}
    else:
        state = {"refreshed": len(ids), "vector_available": False, "pending": pending}
    if (Path(root) / "fixture-wrong-index-receipt").exists():
        return 0, "wrong-provider", json.dumps(state), ""
    if (Path(root) / "fixture-change-index-binding").exists():
        with storage.connection(write=True) as db:
            db.execute("UPDATE generation_bindings SET provider_id='sqlite_vec_l3' WHERE generation_id=?", (generation,))
    return 0, provider, json.dumps(state), ""


def refresh_facet(root, generation, request, embedding_values):
    return _index(root, generation, request, swap=False)


def swap_index_facet(root, generation, request, embedding_values):
    return _index(root, generation, request, swap=True)
