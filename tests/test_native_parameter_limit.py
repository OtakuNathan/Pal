"""Exercise the native parameter audit against a tiny, isolated Ninja graph."""

from pathlib import Path
import shutil
import subprocess
import sys

import pytest


pytestmark = pytest.mark.skipif(
    not shutil.which("ninja") or not shutil.which("clang-query-19"),
    reason="requires Ninja and Clang Query 19",
)


def _check(root: Path, source: str) -> subprocess.CompletedProcess[str]:
    src = root / "src"
    src.mkdir(exist_ok=True)
    (src / "unit.cpp").write_text(source)
    (root / "CMakeCache.txt").write_text(f"CMAKE_HOME_DIRECTORY:INTERNAL={src}\n")
    (root / "build.ninja").write_text(
        "rule compile\n"
        "  command = clang++-19 -std=c++20 -Wall -MD -MF unit.d -o $out -c $in\n"
        "build unit.o: compile src/unit.cpp\n"
        "build pal-native-bundle: phony unit.o\n"
    )
    script = Path(__file__).resolve().parents[1] / "scripts/native/check_parameter_limit.py"
    result = subprocess.run([sys.executable, script, root], text=True, capture_output=True)
    assert not (root / "unit.o").exists()
    assert not (root / "unit.d").exists()
    return result


def test_parameter_limit_counts_written_signatures(tmp_path):
    ten = ", ".join(["int"] * 10)
    ok = _check(tmp_path, f"""
        void at_limit({ten});
        template<class... Args> void pack(Args...) {{}}
        int main() {{ pack(1,2,3,4,5,6,7,8,9,10,11); }}
    """)
    assert ok.returncode == 0 and "1/1" in ok.stdout, ok
    (tmp_path / "src/public.hpp").write_text(f"void over_limit({ten}, int);\n")
    too_many = _check(tmp_path, f"""
        #include "public.hpp"
        auto callback = []({ten}, auto value) {{ return value; }};
    """)
    assert too_many.returncode == 1, too_many
    assert "public.hpp:" in too_many.stderr and "unit.cpp:" in too_many.stderr, too_many
    assert "2 matches." in too_many.stderr, too_many


def test_parameter_limit_preserves_ordinary_build_warnings(tmp_path):
    (tmp_path / "src").mkdir()
    (tmp_path / "src/header.hpp").write_text("#warning visible_in_audit\n")
    result = _check(tmp_path, '#include "header.hpp"\n')
    assert result.returncode == 0, result
    assert "warning: visible_in_audit" in result.stderr, result


def test_parameter_limit_rejects_incomplete_ast(tmp_path):
    broken = _check(tmp_path, '#include "no_such_header.hpp"\n')
    assert broken.returncode == 1 and "error:" in broken.stderr, broken
