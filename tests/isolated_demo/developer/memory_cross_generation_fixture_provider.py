"""Second physical provider identity using the real SQLite canonical layout.

This fixture deliberately reuses the physical repository implementation,
not the resident or migration manager. It has a distinct L3 provider ID
for all physical effects, including the committed postpublication index.
"""
from pathlib import Path
import time

from pal.plugins.l3 import native_review_facade as physical

PROVIDER = "fixture-cross"


def review_binding_facet(root, provider, generation):
    return physical.review_binding_facet(root, provider, generation, _expected_provider=PROVIDER)


def review_facet(root, generation, request, embedding):
    return physical.review_facet(root, generation, request, embedding, _expected_provider=PROVIDER)


def refresh_facet(root, generation, request, embedding):
    return physical.refresh_facet(root, generation, request, embedding, _expected_provider=PROVIDER)


def swap_index_facet(root, generation, request, embedding):
    return physical.swap_index_facet(root, generation, request, embedding, _expected_provider=PROVIDER)


def swap_generation_facet(root, provider, source_provider, source, request, embedding):
    root_path = Path(root)
    kind, candidate, _payload = request
    if kind == 1 and (root_path / "cross-hold-copy").exists():
        (root_path / "cross-entered-copy").touch()
        deadline = time.monotonic() + 20
        while not (root_path / "cross-release-copy").exists():
            if time.monotonic() >= deadline:
                return 2, provider, "", "", "", "Cross-provider fixture copy timed out"
            time.sleep(.01)
    if kind == 1 and (root_path / "cross-refuse-copy").exists():
        return 1, provider, "", "", "", "Cross-provider fixture copy refused"
    if kind == 4 and (root_path / "cross-refuse-bind").exists():
        return 1, provider, "", "", "", "Cross-provider fixture bind refused"
    return physical.swap_generation_facet(root, provider, source_provider, source, request, embedding, _expected_provider=PROVIDER)
