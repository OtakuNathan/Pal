"""Static developer text shared by the plugin registration and portable provider."""

SKILL_GUIDE = (
    "Skills are reference manuals for reusable procedures, debugging, review, and platform "
    "operations. Reuse applicable loaded manuals. When you need a manual and know its ID, "
    "use inject_skill directly. Otherwise use search_skills with a concise scenario, then "
    "inject_skill for a useful match. Search results describe manuals; injection loads their contents.\n"
    "A name mention alone does not require injection. Resolve "
    "relevant runtime or platform constraints before acting; report a concrete blocker if required "
    "guidance is unavailable."
)
