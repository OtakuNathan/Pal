"""Compile and verify the built-in plugin contracts in disposable private stores."""
import argparse
import asyncio
import importlib
import json
from pathlib import Path
from tempfile import TemporaryDirectory

from pal.plugins.private_state import SCHEMAS, create_store

BUILTINS = "skill web_fetch web_search artifact emotion proactive mcp lsp android_pairing dreaming bunshin".split()


def render(name: str) -> str:
    endpoint = importlib.import_module(f"pal.plugins_builtin.{name}.sidecar")
    with TemporaryDirectory(dir="/tmp") as directory:
        root = Path(directory) / name
        if name in SCHEMAS:
            create_store(root, name)
        else:
            root.mkdir(mode=0o700)
        if name == "dreaming":
            import sqlite3
            from importlib.resources import files
            (root / "memory").mkdir()
            with sqlite3.connect(root / "memory/archive.sqlite3") as db:
                db.executescript(files("pal.memory").joinpath("catalogue_schema.sql").read_text())
                db.execute("INSERT INTO memory_head VALUES(1,'fixture')")
                db.execute("INSERT INTO generation_bindings(generation_id,provider_id) VALUES('fixture','sqlite_vec_l3')")
        plugin = endpoint.build(root, describe=True) if name == "bunshin" else endpoint.build(root)
        try:
            return json.dumps(json.loads(plugin.describe()), indent=2, ensure_ascii=False) + "\n"
        finally:
            asyncio.run(plugin.close())


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true")
    parser.add_argument("names", nargs="*")
    args = parser.parse_args()
    for name in args.names or BUILTINS:
        if name not in BUILTINS:
            parser.error(f"unknown builtin {name}")
        path = Path(__file__).resolve().parents[1] / "python/pal/plugins_builtin" / name / "sidecar.json"
        payload = render(name)
        print(name, len(payload.encode()), flush=True)
        if args.check:
            if path.read_text() != payload:
                raise SystemExit(f"Stale plugin declaration {path}")
        else:
            path.write_text(payload)
