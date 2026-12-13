"""Physical provider fixture: delay real operations at explicit local test gates."""
from pathlib import Path
import time

from pal.memory.storage import MemoryStorage
from pal.plugins.l3.native_review_facade import (
    review_binding_facet, review_facet, refresh_facet, swap_index_facet, swap_generation_facet as _generation,
)


def swap_generation_facet(root, provider, source_provider, source, request, embedding):
    kind, _, _ = request
    if kind == 0:
        gate = "admit"
    elif kind == 1:
        gate = "copy"
    elif kind == 2 and MemoryStorage(Path(root)).is_frozen(source):
        gate = "final"
    else:
        gate = None
    if gate and (Path(root) / f"fixture-hold-{gate}").exists():
        (Path(root) / f"fixture-entered-{gate}").touch()
        deadline = time.monotonic() + 30
        while not (Path(root) / f"fixture-release-{gate}").exists():
            if time.monotonic() >= deadline:
                return 2, provider, "", "", "", "Fixture gate timed out"
            time.sleep(.01)
    if kind == 1 and (Path(root) / "fixture-fail-copy").exists():
        return 2, provider, "", "", "", "Fixture physical copy refusal"
    return _generation(root, provider, source_provider, source, request, embedding)
