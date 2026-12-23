"""Check static tool declarations without importing providers or touching a runtime."""
import ast
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PAL = ROOT / "python/pal"


def check(row, source):
    name = row.get("alias", "<unknown>")
    safe = row.get("is_parallel_safe")
    access = row.get("lifecycle_access")
    if type(safe) is not bool or access not in ("shared", "owner_managed", "exclusive") or (safe and access != "shared"):
        raise ValueError(f"{source}: {name} requires boolean is_parallel_safe and compatible lifecycle_access")
    execution = row.get("search_contract", {}).get("execution", {})
    for key in ("is_parallel_safe", "lifecycle_access"):
        if key in execution and (type(execution[key]) is not type(row[key]) or execution[key] != row[key]):
            raise ValueError(f"{source}: {name} inconsistent {key}")


def main():
    core = PAL / "execution/native_core.json"
    for section in json.loads(core.read_bytes()).values():
        for row in section.get("tools", []):
            check(row, core)
    for root in (PAL / "plugins_builtin", ROOT / "plugins", ROOT / "providers"):
        for path in root.glob("*/sidecar.json"):
            for row in json.loads(path.read_bytes())["tools"]:
                check(row, path)
    presets = set()
    semantics = PAL / "execution/tool_semantics.py"
    if semantics.exists():
        presets = {node.targets[0].id for node in ast.parse(semantics.read_bytes()).body
                   if isinstance(node, ast.Assign) and isinstance(node.targets[0], ast.Name)
                   and node.targets[0].id.startswith(("DIRECT_", "INDIRECT_"))}
    for root in (PAL, ROOT / "plugins", ROOT / "providers"):
        for path in root.rglob("*.py"):
            check_source(path, presets)


def check_source(path: Path, presets: set[str]) -> None:
    tree = ast.parse(path.read_bytes(), filename=str(path))
    aliases = {
        item.asname: item.name
        for node in ast.walk(tree)
        if isinstance(node, ast.ImportFrom) and (node.level or (node.module or "").startswith("pal."))
        for item in node.names if item.asname
    }

    def name_of(expr):
        if isinstance(expr, ast.Name):
            return aliases.get(expr.id, expr.id)
        if isinstance(expr, ast.Attribute):
            return expr.attr
        return None

    for node in ast.walk(tree):
        if not isinstance(node, ast.Call):
            continue
        name = name_of(node.func)
        fields = {k.arg: k.value for k in node.keywords}
        if name in ("capability_action", "CapabilityActionBlueprint"):
            value = fields.get("execution")
            if value is None or isinstance(value, ast.Constant) or name_of(value) in presets:
                raise ValueError(f"{path}:{node.lineno}: explicit execution contract required")
        elif (name in presets or name in ("FacetToolDescriptor", "ToolExecutionSemantics", "execution_semantics")
              or (name == "tool" and "alias" in fields)):
            value = fields.get("is_parallel_safe")
            if value is None or (isinstance(value, ast.Constant) and type(value.value) is not bool):
                raise ValueError(f"{path}:{node.lineno}: {name} requires boolean is_parallel_safe")


if __name__ == "__main__":
    main()
