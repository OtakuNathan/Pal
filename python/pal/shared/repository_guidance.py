"""Static repository guidance shared by the core and software profiles."""
from importlib.resources import files

REPOSITORY_WORK_GUIDANCE = files("pal.shared").joinpath("repository_guidance.txt").read_text(encoding="utf-8").strip()
