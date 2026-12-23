import pytest

from pal.execution.native_tool_facet import FacetToolDescriptor
from pal.execution.tool_semantics import INDIRECT_LIFECYCLE, INDIRECT_LOCAL_READ, INDIRECT_LOCAL_WRITE
from scripts.check_tool_scheduling import check


def test_scheduling_is_a_required_choice_independent_of_effect():
    with pytest.raises(TypeError):
        INDIRECT_LOCAL_READ()
    with pytest.raises(TypeError):
        FacetToolDescriptor(alias="example", canonical="x", description="x", input_schema={})
    assert not INDIRECT_LOCAL_READ(is_parallel_safe=False).is_parallel_safe
    assert INDIRECT_LOCAL_WRITE(is_parallel_safe=True).is_parallel_safe
    with pytest.raises(ValueError):
        INDIRECT_LIFECYCLE(is_parallel_safe=True)


@pytest.mark.parametrize("flag", [None, 0, 1, "false", "true"])
def test_scheduling_rejects_coercion(flag):
    with pytest.raises(ValueError):
        INDIRECT_LOCAL_READ(is_parallel_safe=flag)
    with pytest.raises(ValueError):
        check({"lifecycle_access": "shared", "is_parallel_safe": flag}, "fixture")


@pytest.mark.parametrize("access", ["exclusive", "owner_managed", "other"])
def test_manifest_rejects_conflicting_contracts(access):
    row = {"lifecycle_access": access, "is_parallel_safe": True}
    with pytest.raises(ValueError):
        check(row, "fixture")
    row["lifecycle_access"] = "shared"
    row["search_contract"] = {"execution": {"is_parallel_safe": False}}
    with pytest.raises(ValueError):
        check(row, "fixture")


@pytest.mark.parametrize("source", [
    '@plugin.tool(alias="probe")\ndef probe(): pass',
    '@capability_action (namespace="x")\ndef probe(): pass',
    'from pal.shared import capability_action as action\n@action()\ndef probe(): pass',
    'from pal.execution.tool_semantics import DIRECT_NONE as preset\npreset()',
    'from pal.execution import tool_semantics as sem\ncapability_action(execution=sem.DIRECT_NONE)',
    'from pal.execution.native_tool_facet import FacetToolDescriptor as D\nD(alias="probe")',
    'capability_action(execution=sem.DIRECT_NONE(is_parallel_safe=1))',
])
def test_checker_rejects_missing_schedule_across_spelling_variants(tmp_path, monkeypatch, source):
    from scripts import check_tool_scheduling as audit

    monkeypatch.setattr(audit, "ROOT", tmp_path)
    monkeypatch.setattr(audit, "PAL", tmp_path / "python/pal")
    folder = audit.PAL / "execution"
    folder.mkdir(parents=True)
    (folder / "native_core.json").write_text("{}")
    (folder / "tool_semantics.py").write_text("DIRECT_NONE = factory()")
    (folder / "example.py").write_text(source)
    with pytest.raises(ValueError, match="example.py:"):
        audit.main()


def test_checker_accepts_explicit_choices_and_ignores_strings(tmp_path):
    from scripts.check_tool_scheduling import check_source

    path = tmp_path / "provider.py"
    path.write_text('''
from pal.execution.tool_semantics import DIRECT_NONE as preset
from pal.shared import capability_action as action

@action(execution=preset(is_parallel_safe=False))
def probe():
    return "@service.tool(alias='example')"

@plugin.tool(alias="echo", is_parallel_safe=True)
def echo():
    pass
''')
    check_source(path, {"DIRECT_NONE"})
