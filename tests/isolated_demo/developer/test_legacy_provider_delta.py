"""The provider diagnostic must reject changes outside the named guidance edits."""
from copy import deepcopy

import pytest


def records(root):
    old = ("Keep this line.\n</pal_defaults>\n</operating_guidance>\n"
           "Use read_tool only for directory entries\n"
           f"{root}/reference-root/data/conversation-history")
    new = ("Keep this line.\n\nRepository guidance.\n</pal_defaults>\n</operating_guidance>\n"
           "Use man_tool only for directory entries\n"
           f"{root}/native-root/data/conversation-history")

    def record(text, handle, identifier):
        messages = [{"role": "system", "content": text}, {"role": "user", "content": "read_tool"}]
        return ["turn-1", handle, 1, ["json", {"messages": messages}], deepcopy(messages[:1]),
                [{"name": "metric_record"}], {"stream": False}, {"request_id": "llm_" + identifier * 32}]

    return record(old, None, "a"), record(new, 1, "b")


def test_diagnostic_does_not_edit_evidence_or_accept_reused_request_ids(tmp_path):
    from tests.isolated_demo.developer.audit_legacy_provider import compare_request

    pair = records(tmp_path)
    seen = (set(), set())
    compare_request(*pair, tmp_path, "Repository guidance.", seen)
    assert pair == records(tmp_path)
    with pytest.raises(AssertionError):
        compare_request(*pair, tmp_path, "Repository guidance.", seen)


@pytest.mark.parametrize("field", ["user", "system", "prefix", "tool", "route", "id"])
def test_diagnostic_detects_other_request_differences(tmp_path, field):
    from tests.isolated_demo.developer.audit_legacy_provider import compare_request

    old, new = records(tmp_path)
    messages = new[3][1]["messages"]
    if field == "user":
        messages[1]["content"] = "man_tool"
    elif field == "system":
        messages[0]["content"] += " extra"
        new[4][0]["content"] = messages[0]["content"]
    elif field == "prefix":
        new[4][0]["content"] += " extra"
    elif field == "tool":
        new[5][0]["name"] = "changed"
    elif field == "route":
        new[6]["stream"] = 0
    else:
        new[7]["request_id"] = "missing"
    with pytest.raises(AssertionError):
        compare_request(old, new, tmp_path, "Repository guidance.", (set(), set()))
