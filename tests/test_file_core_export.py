"""The standalone File Core must not depend on the Pal checkout's include paths."""

import re
from pathlib import Path

from scripts.export_file_core import NATIVE, ROOT, export


def test_worker_receives_transitive_native_headers(tmp_path: Path) -> None:
    export(tmp_path)
    export(tmp_path, check=True)
    src = ROOT / "src"
    includes = (src / "include", src / "detail/atomic", src / "execution", src)
    directive = re.compile(r'^\s*#\s*(?:include|define\s+SM_DEF)\s*"([^"]+)"', re.MULTILINE)
    for name in NATIVE:
        source = src / name
        if source.suffix not in {".hpp", ".inc", ".def"}:
            continue
        for target in directive.findall(source.read_text()):
            for directory in (source.parent, *includes):
                dependency = (directory / target).resolve()
                if dependency.is_file() and dependency.is_relative_to(src):
                    header = dependency.relative_to(src)
                    assert (tmp_path / "native" / header).is_file(), (name, header)
                    break
