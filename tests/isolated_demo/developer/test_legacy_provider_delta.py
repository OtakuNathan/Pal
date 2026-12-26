"""The provider diagnostic must reject changes outside the named guidance edits."""
from copy import deepcopy

import pytest


def records(root):
    from tests.isolated_demo.developer.audit_legacy_provider import GUIDANCE_EDITS

    old = ("Keep this line.\n</pal_defaults>\n</operating_guidance>\n"
           "Use read_tool only for directory entries\n"
           f"{root}/reference-root/data/conversation-history")
    new = ("Keep this line.\n\nRepository guidance.\n</pal_defaults>\n</operating_guidance>\n"
           "Use man_tool only for directory entries\n"
           f"{root}/native-root/data/conversation-history")

    old += "\n" + "\n".join(before for before, _ in GUIDANCE_EDITS)
    new += "\n" + "\n".join(after for _, after in GUIDANCE_EDITS)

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


@pytest.mark.parametrize("mutation", ["none", "effect", "hint", "retry", "wrong_turn", "wrong_script"])
def test_only_the_exact_revocation_notice_can_change_the_resubmission(tmp_path, mutation):
    from tests.isolated_demo.developer.audit_legacy_provider import compare_request

    old, new = records(tmp_path)
    body = "tool metric_record was refused at the authority check"
    hint = "\nStop here and report the blocker. Do not retry this operation."
    suffix = ('\n\nTool result metadata: {"effect":"not_started","error_code":"revoked",'
              '"kind":"rejected","retry":"do_not_retry"}')
    for row, text in ((old, body + suffix), (new, body + hint + suffix)):
        row[3][1]["messages"].extend([
            {"role": "assistant"},
            {"role": "tool", "tool_call_id": "call_1", "content": [{"type": "text", "text": text}]},
        ])
    record = new[3][1]["messages"][3]["content"][0]
    if mutation == "effect":
        record["text"] = record["text"].replace("not_started", "applied")
    if mutation == "hint":
        record["text"] = record["text"].replace(hint, "\nJust retry.")
    if mutation == "retry":
        record["text"] = record["text"].replace("do_not_retry", "safe")

    def compare():
        compare_request(old, new, tmp_path, "Repository guidance.", (set(), set()),
                        script="ordinary" if mutation == "wrong_script" else "revoked_tool",
                        number=1 if mutation == "wrong_turn" else 2)

    if mutation == "none":
        compare()
        assert old[3][1]["messages"][3]["content"][0]["text"] == body + suffix
    else:
        with pytest.raises(AssertionError):
            compare()


@pytest.mark.parametrize("index", range(3))
@pytest.mark.parametrize("mutation", ["missing", "duplicate", "different"])
def test_diagnostic_requires_each_exact_file_and_memory_edit(tmp_path, index, mutation):
    from tests.isolated_demo.developer.audit_legacy_provider import GUIDANCE_EDITS, compare_request

    old, new = records(tmp_path)
    before, after = GUIDANCE_EDITS[index]
    if mutation == "different":
        target, original, replacement = new, after, after + "extra"
    else:
        target, original, replacement = old, before, "" if mutation == "missing" else before * 2
    # Body and prefix agree, so the rejection must come from the edit itself.
    for message in (target[3][1]["messages"][0], target[4][0]):
        message["content"] = message["content"].replace(original, replacement)
    with pytest.raises(AssertionError):
        compare_request(old, new, tmp_path, "Repository guidance.", (set(), set()))
