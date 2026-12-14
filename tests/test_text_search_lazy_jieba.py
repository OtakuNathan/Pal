"""ASCII search terms must not load jieba's dictionary; CJK text still may."""
from __future__ import annotations

import os
import subprocess
import sys

import pytest

from pal.shared.text_search import jieba_search_terms


@pytest.mark.parametrize(
    "text, expected",
    [
        ("read_result_snapshot PROGRESS, done", ("read_result_snapshot", "progress", "done")),
        ("Checklist progress", ("checklist", "progress")),
        ("upsert-checklist.v2  beta", ("upsert-checklist.v2", "beta")),
        ("don't", ("don", "t")),
        ("", ()),
        ("  \n ", ()),
    ],
)
def test_ascii_terms_are_unchanged_without_segmentation(text, expected):
    assert jieba_search_terms(text) == expected


def test_cjk_text_is_still_segmented():
    assert "清单" in jieba_search_terms("查看清单进度")


def test_ascii_only_terms_do_not_initialize_jieba():
    code = "\n".join([
        "import jieba",
        "from pal.shared.text_search import jieba_search_terms",
        "assert not jieba.dt.initialized",
        "assert jieba_search_terms('checklist progress') == ('checklist', 'progress')",
        "assert not jieba.dt.initialized, 'ASCII terms must not load the jieba dictionary'",
        "assert '清单' in jieba_search_terms('查看清单进度')",
        "assert jieba.dt.initialized, 'CJK terms must still segment with the dictionary'",
    ])
    env = {**os.environ, "PYTHONPATH": os.pathsep.join(path for path in sys.path if path)}
    result = subprocess.run([sys.executable, "-c", code], capture_output=True, text=True, env=env, timeout=120)
    assert result.returncode == 0, result.stderr


def test_batch_tokenizer_has_no_provider_dependency():
    code = """
import json
import sys
from pal.shared.text_search import archive_terms_facet, jieba_search_terms

texts = ["查看清单进度", "", "Pal-v2 设置", "查看清单进度"]
rows = json.loads(archive_terms_facet(json.dumps(texts)))
assert rows == [list(jieba_search_terms(text)) for text in texts]
assert not any(name.startswith(("pal.plugins.l3", "pal.memory.")) for name in sys.modules)
"""
    env = {**os.environ, "PYTHONPATH": os.pathsep.join(path for path in sys.path if path)}
    result = subprocess.run([sys.executable, "-c", code], capture_output=True, text=True, env=env, timeout=120)
    assert result.returncode == 0, result.stderr


@pytest.mark.parametrize("batch", ['"text"', "null", '["ok", 42]', "{}"])
def test_batch_tokenizer_rejects_invalid_rows(batch):
    from pal.shared.text_search import archive_terms_facet

    with pytest.raises(ValueError, match="invalid archive tokenization batch"):
        archive_terms_facet(batch)
