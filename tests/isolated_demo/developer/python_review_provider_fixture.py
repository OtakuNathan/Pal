"""Private delayed receipt for the image/owner shutdown test."""
from pathlib import Path
import time

from pal.plugins.l3.native_review_facade import review_binding_facet
from pal.plugins.l3.native_review_facade import review_facet as actual_review_facet


def review_facet(root, generation, request, embedding_values):
    if request[0] == 2:
        directory = Path(root)
        (directory / "private-review-worker-started").write_text("entered")
        deadline = time.monotonic() + 12
        while not (directory / "private-review-worker-release").is_file():
            if time.monotonic() >= deadline:
                raise RuntimeError("private receipt deadline expired")
            time.sleep(.025)
    return actual_review_facet(root, generation, request, embedding_values)
