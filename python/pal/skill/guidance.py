"""Static developer text shared by the plugin registration and portable provider."""

SKILL_GUIDE = """Reuse applicable manuals already in context.

When a manual is needed and its ID is known, invoke inject_skill through call_tool.
If the ID is unknown, first invoke search_skills through call_tool with a concise scenario.
Search results describe manuals. Injection loads their contents.

Mentioning a skill does not automatically require loading it.
Resolve relevant runtime and platform constraints before acting.
Report a concrete blocker if required guidance is unavailable."""
