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
