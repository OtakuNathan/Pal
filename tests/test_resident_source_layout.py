"""Keep source, Python distribution and the test-only legacy host independent."""
from pathlib import Path
import tomllib


ROOT = Path(__file__).resolve().parents[1]


def test_native_and_python_sources_are_separate():
    native = ROOT / "src"
    assert (native / "CMakeLists.txt").is_file()
    assert (native / "kernel/resident.cpp").is_file()
    assert not (native / "pal").exists()
    assert not list(native.rglob("*.py"))
    assert not list(native.rglob("*.pyi"))
    assert not (ROOT / "experiments/native_core/CMakeLists.txt").exists()

    config = tomllib.loads((ROOT / "pyproject.toml").read_text())
    packaging = config["tool"]["setuptools"]
    assert packaging["package-dir"] == {"": "python"}
    assert packaging["packages"]["find"]["where"] == ["python"]
    assert (ROOT / "python/pal/native_launch.py").is_file()
    assert not (ROOT / "python/pal/core/turn_executor.py").exists()
