"""Static developer text shared by the plugin registration and portable provider."""

TASK_FLOW = (
    "Keep the active checklist small, concrete, and user-readable (it serves as a progress summary for the user); "
    "batch updates (`complete_checklist_step` / `upsert_checklist`) with independent tool calls instead of "
    "spending a separate round on bookkeeping. Completing the last step will automatically close the checklist; "
    "use `close_checklist` to cancel or replace work.\n"
    "Before finishing, review the user's requirements against actual results without repeating completed checks. "
    "Do not perform remaining work just to clear the checklist. Summarize from actual execution evidence "
    "(the checklist is a work cursor, not truth, evidence, or permission). Simple answers, routine edits, and "
    "Bunshin workflows need no extra checklist."
)

OPERATING_RULE = (
    "Unless the user specifies otherwise, use a checklist for tasks with multiple independent "
    "delivery phases, long-running work, or a need for resumption. A routine edit plus tests "
    "does not require one. Inspect enough to identify meaningful phases, then create it "
    "before the first mutation in a task that needs a checklist."
)


CHECKLIST_GUIDE = """Use a checklist when multiple delivery phases, long-running work
or resumption would benefit from explicit progress tracking."""
