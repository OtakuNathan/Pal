"""The installed package grants service registration, never a runtime string."""
import json
from types import SimpleNamespace

import pytest

from pal.execution import native_tool_facet as facet


def _configure(root, *names):
    (root / "config").mkdir()
    (root / "config/native_tool_providers.json").write_text(json.dumps({
        "modules": [f"pal.plugins_builtin.{name}.native_tools" for name in names],
    }))


def test_installed_service_selection_uses_the_packaged_contract(tmp_path, monkeypatch):
    # A new service requires no name in the native executable or its adapter.
    manifest = tmp_path / "package" / "sample" / "plugin.toml"
    manifest.parent.mkdir(parents=True)
    manifest.write_text('''plugin_id="sample"
module_id="sample"
version="2.3"
lifecycle_protocol="raii.v1"
[native_tools]
registration="service.v1"
''')
    monkeypatch.setattr(facet, "files", lambda _: tmp_path / "package")
    calls = []
    provider = SimpleNamespace(
        register_service_native_tools=lambda *_: calls.append("service"),
        register_native_tools=lambda *_: calls.append("ordinary"),
    )
    monkeypatch.setattr(facet, "importlib", SimpleNamespace(import_module=lambda _: provider))
    _configure(tmp_path, "sample")
    root = str(tmp_path)
    candidates = (("sample", "2.3"), ("not_requested", "1"))
    try:
        assert facet.open_installed_tool_facet(root, "", candidates) == 0
        assert facet.open_installed_tool_facet(root, "", candidates) == 0
        assert facet.open_installed_tool_facet(root, "", ()) == 1
        assert calls == ["service"]
    finally:
        assert facet.close_tool_facet(root) == 0
    try:
        assert facet.open_installed_tool_facet(root, "", ()) == 0
        assert calls == ["service", "ordinary"]
    finally:
        assert facet.close_tool_facet(root) == 0


@pytest.mark.parametrize("candidates", [
    (("skill", "wrong"),), (("skill", "1.0.0"),) * 2,
    ("pal.plugins_builtin.skill.native_tools",), (("skill", 1),), (("skill",),),
])
def test_install_mismatch_refuses_before_first_import(tmp_path, monkeypatch, candidates):
    _configure(tmp_path, "checklist", "skill")
    monkeypatch.setattr(facet, "importlib", SimpleNamespace(import_module=lambda _: pytest.fail("imported")))
    assert facet.open_installed_tool_facet(str(tmp_path), "", candidates) == 1
    assert json.loads(facet.describe_tool_facet(str(tmp_path)))["ok"] is False


def test_runtime_manifest_cannot_upgrade_ordinary_provider(tmp_path, monkeypatch):
    _configure(tmp_path, "checklist")
    runtime = tmp_path / "plugins/_builtin/checklist/plugin.toml"
    runtime.parent.mkdir(parents=True)
    runtime.write_text('[native_tools]\nregistration="service.v1"\n')
    calls = []
    provider = SimpleNamespace(register_native_tools=lambda *_: calls.append("ordinary"))
    monkeypatch.setattr(facet, "importlib", SimpleNamespace(import_module=lambda _: provider))
    try:
        assert facet.open_installed_tool_facet(str(tmp_path), "", (("checklist", "1.0.0"),)) == 0
        assert calls == ["ordinary"]
    finally:
        assert facet.close_tool_facet(str(tmp_path)) == 0


@pytest.mark.parametrize("case", ["valid", "direct", "renamed", "foreign", "zero", "nan", "boolean", "extra"])
def test_transform_must_match_one_indirect_registration(tmp_path, monkeypatch, case):
    _configure(tmp_path, "sample")
    manifest = tmp_path / "package/sample/plugin.toml"
    manifest.parent.mkdir(parents=True)
    tokens = {"zero": "0", "boolean": "true"}.get(case, "512")
    temperature = "nan" if case == "nan" else "0.7"
    manifest.write_text(f'''plugin_id="sample"
module_id="sample"
version="1"
lifecycle_protocol="raii.v1"
[native_tools]
registration="service.v1"
[native_tools.isolated_transform]
alias="summarize"
canonical="op_summarize"
output_tokens={tokens}
temperature={temperature}
''' + ('endpoint="other"\n' if case == "extra" else ""))
    monkeypatch.setattr(facet, "files", lambda _: tmp_path / "package")
    closed = []

    def mount(register, root, policy):
        register(facet.FacetToolDescriptor(
            "foreign" if case == "foreign" else "summarize",
            "op_other" if case == "renamed" else "op_summarize",
            "Summarize", {}, mode="direct" if case == "direct" else "indirect",
        ), lambda *_: None)
        register(facet.FacetToolDescriptor("other", "op_other", "Other", {}, mode="indirect"), lambda *_: None)
        return lambda: closed.append(root)

    provider = SimpleNamespace(register_service_native_tools=mount)
    monkeypatch.setattr(facet, "importlib", SimpleNamespace(import_module=lambda _: provider))
    root = str(tmp_path)
    try:
        code = facet.open_installed_tool_facet(root, "", (("sample", "1"),))
        description = json.loads(facet.describe_tool_facet(root))
        if case == "valid":
            assert code == 0
            tools = {item["alias"]: item for item in description["tools"]}
            assert tools["summarize"]["isolated_transform"] == {"output_tokens": 512, "temperature": 0.7}
            assert "isolated_transform" not in tools["other"]
        else:
            assert code == 1 and not description["ok"]
            assert closed == ([tmp_path] if case in {"direct", "renamed", "foreign"} else [])
    finally:
        assert facet.close_tool_facet(root) == 0


@pytest.mark.parametrize("failure", ["none", "close", "direct", "duplicate"])
def test_generations_keep_registration_until_last_release(tmp_path, monkeypatch, failure):
    _configure(tmp_path, "sample", "second")
    root = str(tmp_path)
    history = []
    version = 0
    entry = "pal.plugins_builtin.sample.native_tools"
    second = "pal.plugins_builtin.second.native_tools"

    def provider(name):
        def register(add, path, policy):
            nonlocal version
            version += 1
            marker = f"{name}-{version}"
            history.append(("open", marker))
            alias = "second" if failure == "duplicate" and version == 3 else name
            mode = "direct" if failure == "direct" and version == 3 else "indirect"
            add(facet.FacetToolDescriptor(alias, "op_" + name, name, {}, mode=mode),
                lambda *_: facet.FacetToolOutcome(True, marker))

            def close():
                history.append(("close", marker))
                if failure == "close" and marker == "sample-1" and history.count(("close", marker)) == 1:
                    raise OSError("private cleanup details")
            return close
        return SimpleNamespace(register_native_tools=register)

    providers = {entry: provider("sample"), second: provider("second")}
    monkeypatch.setattr(facet, "importlib", SimpleNamespace(import_module=providers.__getitem__))
    assert facet.open_tool_facet(root) == 0

    def stage(base, new, module, attach):
        return json.loads(facet.stage_tool_generation(root, base, new, module, attach))

    def invoke(generation, name="sample"):
        return facet.invoke_tool_generation(root, generation, (
            "turn", "call", name, "op_" + name, "{}", "indirect", 0, 0, 1,
        ))

    try:
        assert not stage(1, 2, "unconfigured", False)["ok"]
        assert not stage(1, 2, entry, True)["ok"]
        candidate = stage(1, 2, entry, False)
        assert [row["alias"] for row in candidate["tools"]] == ["second"]
        assert candidate["generation"] == 2
        assert invoke(1)[3] == "sample-1" and not invoke(2)[1]
        assert invoke(2, "second")[3] == "second-2"
        assert not invoke(0)[0] and not invoke(True)[0]
        assert not stage(2, 3, entry, True)["ok"]
        assert facet.release_tool_generation(root, 1) == int(failure == "close")
        assert not invoke(1)[0]
        assert not stage(2, 2, entry, True)["ok"]
        if failure != "none":
            assert not stage(2, 3, entry, True)["ok"]
            assert not invoke(3)[0]
            if failure != "close":
                assert history[-1] == ("close", "sample-3")
            return
        assert stage(2, 3, entry, True)["ok"]
        assert invoke(3)[3] == "sample-3" and not invoke(2)[1]
        assert facet.release_tool_generation(root, 3) == 0  # Candidate rejected.
        assert not stage(2, 3, entry, True)["ok"]
        assert stage(2, 4, entry, True)["ok"]
        assert facet.release_tool_generation(root, 2) == 0
        assert invoke(4)[3] == "sample-4" and invoke(4, "second")[3] == "second-2"
        assert facet.release_tool_generation(root, 4) == 1
        assert ("close", "second-2") not in history
    finally:
        assert facet.close_tool_facet(root) == 0
        assert history.count(("close", "second-2")) == 1
        assert history.count(("close", "sample-1")) == (2 if failure == "close" else 1)
