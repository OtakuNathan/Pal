"""Private malformed physical receipt used to exercise native refusal."""
from pal.plugins.l3.native_review_facade import review_binding_facet
from pal.plugins.l3.native_review_facade import review_facet


def refresh_facet(root, generation, request, embedding_values):
    # A completed-code receipt without any count or vector-health evidence
    # cannot establish that an index refresh completed.
    return 0, "sqlite_vec_l3", "{}", ""
