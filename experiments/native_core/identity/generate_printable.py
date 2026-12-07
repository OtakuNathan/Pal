"""Build-time Unicode printability for the paired legacy identity renderer."""
from pathlib import Path
import sys
import unicodedata

target = Path(sys.argv[1])
ranges = []
start = None
for p in range(sys.maxunicode + 1):
    if chr(p).isprintable():
        if start is None:
            start = p
    elif start is not None:
        ranges.append((start, p - 1))
        start = None
if start is not None:
    ranges.append((start, sys.maxunicode))
target.parent.mkdir(parents=True, exist_ok=True)
value = (
    f"// Unicode {unicodedata.unidata_version}; generated at build time.\n"
    + "constexpr std::pair<std::uint32_t, std::uint32_t> printable_ranges[] = {\n"
    + "".join(f"  {{0x{a:x}, 0x{b:x}}},\n" for a, b in ranges)
    + "};\n"
)
if not target.exists() or target.read_text() != value:
    temporary = target.with_suffix(".tmp")
    temporary.write_text(value)
    temporary.replace(target)
