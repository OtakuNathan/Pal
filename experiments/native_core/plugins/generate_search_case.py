"""Build the SQLite search key mapping with the index writer's Unicode version."""
from pathlib import Path
import sys
import unicodedata


def main(target: Path) -> None:
    rows = []
    for code in range(sys.maxunicode + 1):
        char = chr(code)
        lower = char.lower()
        # Python's only context-sensitive lowercase is Greek final sigma.
        # Derive cased and case-ignorable behavior directly from that rule.
        cased = (char + "Σ").lower().endswith("ς")
        ignored = not cased and ("A" + char + "Σ").lower().endswith("ς")
        if lower != char or cased or ignored:
            first, *rest = map(ord, lower)
            if len(rest) > 1:
                raise ValueError("search lowercase mapping needs more than two code points")
            rows.append(f"{{{code},{first},{rest[0] if rest else 0},{int(cased)},{int(ignored)}}},")
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(f"// Generated from Unicode {unicodedata.unidata_version}\n" + "\n".join(rows) + "\n")


if __name__ == "__main__":
    main(Path(sys.argv[1]))
