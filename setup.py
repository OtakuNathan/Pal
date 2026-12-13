"""Build either the portable Python wheel or an explicit native resident wheel.

Native dependency source roots are caller-supplied; the package build neither
fetches external repositories nor installs system services.
"""
from pathlib import Path
import os
import subprocess
import sys

from setuptools import Extension, setup
from setuptools.command.build_ext import build_ext


class NativeResidentBuild(build_ext):
    def build_extension(self, ext: Extension) -> None:
        source = Path(__file__).resolve().parent / "experiments" / "native_core"
        destination = Path(self.get_ext_fullpath(ext.name)).resolve()
        build = Path(self.build_temp).resolve() / ext.name
        roots = {}
        for dependency in ("FF", "JACQUARD", "PORTAL", "LEASE"):
            variable = f"PAL_NATIVE_{dependency}_INCLUDE_DIR"
            value = os.environ.get(variable)
            if not value or not Path(value).is_dir():
                raise RuntimeError(f"A native wheel requires a local {variable} directory")
            roots[variable] = str(Path(value).resolve())
        cctz = os.environ.get("PAL_NATIVE_CCTZ_SOURCE_DIR")
        if not cctz or not Path(cctz).is_dir():
            raise RuntimeError("A native wheel requires a local PAL_NATIVE_CCTZ_SOURCE_DIR directory")
        roots["PAL_NATIVE_CCTZ_SOURCE_DIR"] = str(Path(cctz).resolve())
        http_enabled = os.environ.get("PAL_BUILD_NATIVE_HTTP") == "1"
        payload_enabled = os.environ.get("PAL_BUILD_NATIVE_HISTORY_PAYLOAD") == "1"
        optional = {
            "PAL_NATIVE_BUILD_HTTP": "ON" if http_enabled else "OFF",
            "PAL_NATIVE_BUILD_IR": "ON" if payload_enabled else "OFF",
            "PAL_NATIVE_MODEL_NOEXCEPT": "ON" if payload_enabled else "OFF",
        }
        if value := os.environ.get("PAL_NATIVE_NLOHMANN_JSON_DIR"):
            optional["nlohmann_json_DIR"] = str(Path(value).resolve())
        for variable, cmake_name in (
            ("PAL_NATIVE_TOMLPLUSPLUS_INCLUDE_DIR", "PAL_NATIVE_TOMLPLUSPLUS_INCLUDE_DIR"),
            ("PAL_NATIVE_SQLITE3_INCLUDE_DIR", "SQLite3_INCLUDE_DIR"),
            ("PAL_NATIVE_SQLITE3_LIBRARY", "SQLite3_LIBRARY"),
            ("PAL_NATIVE_PCRE2_INCLUDE_DIR", "PAL_NATIVE_PCRE2_INCLUDE_DIR"),
            ("PAL_NATIVE_PCRE2_LIBRARY", "PAL_NATIVE_PCRE2_LIBRARY"),
        ):
            if value := os.environ.get(variable):
                optional[cmake_name] = str(Path(value).resolve())
        if http_enabled:
            for variable, cmake_name in (
                ("PAL_NATIVE_CURL_INCLUDE_DIR", "PAL_NATIVE_CURL_INCLUDE_DIR"),
                ("PAL_NATIVE_CURL_LIBRARY", "PAL_NATIVE_CURL_LIBRARY"),
            ):
                if value := os.environ.get(variable):
                    optional[cmake_name] = str(Path(value).resolve())
        build.mkdir(parents=True, exist_ok=True)
        destination.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run([
            "cmake", "-S", str(source), "-B", str(build),
            "-DPAL_NATIVE_BUILD_APP=OFF", "-DPAL_NATIVE_BUILD_TESTS=OFF",
            "-DPAL_NATIVE_BUILD_LIVE=ON", "-DCMAKE_BUILD_TYPE=Release",
            f"-DCMAKE_LIBRARY_OUTPUT_DIRECTORY={destination.parent}",
            f"-DCMAKE_LIBRARY_OUTPUT_DIRECTORY_RELEASE={destination.parent}",
            f"-DPAL_NATIVE_PYTHON_EXECUTABLE={sys.executable}",
            *(f"-D{variable}={value}" for variable, value in {**roots, **optional}.items()),
        ], check=True)
        targets = [ext.name]
        if http_enabled and payload_enabled:
            targets += [f"pal_model_{shape}" for shape in (
                "openai_completion", "anthropic_messages", "openai_response", "gemini_interactions", "default_assembly", "common_strategies", "deepseek_assembly", "gemini_assembly", "chatgpt_assembly")]
        command = ["cmake", "--build", str(build), "--config", "Release",
                   "--target", *targets]
        if self.parallel:
            command.extend(("--parallel", str(self.parallel)))
        subprocess.run(command, check=True)
        if not destination.is_file():
            raise RuntimeError(f"Native build did not produce {destination.name}")


native = os.environ.get("PAL_BUILD_NATIVE") == "1"
setup(ext_modules=[Extension("_pal_native_resident", sources=[])] if native else [],
      cmdclass={"build_ext": NativeResidentBuild} if native else {})
