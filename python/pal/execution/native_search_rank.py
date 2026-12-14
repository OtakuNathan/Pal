"""Compile author/tokenizer facts once; native owns every ranking decision."""
from __future__ import annotations
import re
from enum import IntEnum
from typing import Any, Callable, Iterable, Mapping, Protocol, TypeAlias, cast

from pal.execution.discovery_terms import (
    ACTION_WORDS, FUZZY_WORD_GROUPS, INSPECTION_ACTIONS, INSPECTION_CONTEXT_WORDS,
    PURPOSE_STOP_WORDS, QUERY_MODIFIERS, SEARCH_DOMAINS, purpose_terms, tool_search_terms,
)
from pal.execution.domain_search import _noun_form
from pal.execution.search_rank_contract import RankPlan, RankQuery, RankedTool

Words: TypeAlias = tuple[str, ...]
Rule: TypeAlias = tuple[Words, Words, Words]
Intent: TypeAlias = tuple[Words, Words]
RankRow: TypeAlias = tuple[str, str, str, Words, Words, Words, Words, Words, Words, Words, Words, Words, tuple[Rule, ...], tuple[Intent, ...]]
Policy: TypeAlias = tuple[Words, Words, Words, Words, Words, Words, Words, tuple[Words, ...]]
Manifest: TypeAlias = tuple[int, Policy, tuple[RankRow, ...]]
Query: TypeAlias = tuple[str, str, str, Words, Words, Words]
ReceiptRow: TypeAlias = tuple[str, int, int, Words, Words, bool, Words]
Receipt: TypeAlias = tuple[int, tuple[ReceiptRow, ...], Words, tuple[ReceiptRow, ...]]


def _words(values: Iterable[str]) -> Words:
    return tuple(sorted(set(values)))


def _domain_words(values: Iterable[str]) -> Words:
    return _words(_noun_form(word) for word in values if word not in PURPOSE_STOP_WORDS)


def _expanded_intent(phrase: str) -> Intent:
    intent = set(purpose_terms(phrase))
    for word in tuple(intent):
        if len(word) > 4 and word.endswith("ies"):
            intent.add(word[:-3] + "y")
        elif len(word) > 3 and word.endswith("s") and not word.endswith(("ss", "us", "is")):
            intent.add(word[:-1])
    leading = tool_search_terms(phrase.split(" ", 1)[0]) if " " in phrase else ()
    return _words(intent), _words(leading)


def _record(alias: str, record: Mapping[str, Any]) -> RankRow:
    purpose = str(record.get("purpose") or "")
    positive = purpose_terms(purpose)
    opening = re.sub(r"^(?:explicitly|terminally|durably)\s+", "", purpose.strip().lower())
    primary = tool_search_terms(opening.split(" ", 1)[0])
    objects = record.get("search_objects", ())
    vocabulary = record.get("search_terms", objects)
    auxiliary = record.get("search_auxiliary_terms")
    if auxiliary is None:
        auxiliary = set(vocabulary) - set(objects)
    phrases = tuple(str(phrase) for phrase in record.get("search_intents", ()))
    domain_words = set(positive)
    for phrase in auxiliary:
        domain_words.update(tool_search_terms(str(phrase)))
    for phrase in phrases:
        domain_words.update(purpose_terms(phrase))
    rules: tuple[Rule, ...] = tuple(
        (_words(rule["requires_any"]), _words(rule["terms"]),
         _domain_words(word for phrase in rule["terms"] for word in tool_search_terms(str(phrase))))
        for rule in record.get("search_term_rules", ())
    )
    return (alias, alias.lower(), str(record["domain"]), _words(tool_search_terms(alias.lower())),
            _words(tool_search_terms(alias.split("_", 1)[0])), _words(objects), _words(vocabulary),
            _words(record.get("search_scope_terms", ())), _words(positive), _words(primary),
            _domain_words(domain_words), _words(purpose_terms(". ".join(phrases))),
            rules, tuple(_expanded_intent(phrase) for phrase in phrases))


_POLICY: Policy = (
    _words(PURPOSE_STOP_WORDS), _words(ACTION_WORDS), _words(QUERY_MODIFIERS),
    _words(INSPECTION_ACTIONS), _words(INSPECTION_CONTEXT_WORDS), _words(SEARCH_DOMAINS),
    ("never", "not", "without"), tuple(_words(group) for group in FUZZY_WORD_GROUPS),
)


class RankCode(IntEnum):
    OK = 0
    INVALID_MANIFEST = 1
    MISSING = 2
    INVALID_REQUEST = 3


class RankError(RuntimeError):
    def __init__(self, code: RankCode) -> None:
        super().__init__(f"native search rank refused: {code.name.lower()}")
        self.code = code


def _check(code: int) -> None:
    try:
        status = RankCode(code)
    except ValueError as exc:
        raise RuntimeError("unknown native search rank status") from exc
    if status is not RankCode.OK:
        raise RankError(status)


class NativeRankBinding(Protocol):
    def build_receipt(self) -> tuple[int, int]: ...
    def keywords(self, query: Query) -> Receipt: ...
    def domain_rank(self, query: Query) -> Receipt: ...


RankConstructor: TypeAlias = Callable[[Manifest], NativeRankBinding]


class NativeRankModule(Protocol):
    EXECUTION_RANK_ENABLED: int
    ExecutionSearchRank: RankConstructor


def build_rank_manifest(generation: int, records: Mapping[str, Mapping[str, Any]]) -> Manifest:
    """The exact tuple the native rank consumes, built from legacy search records."""
    return (generation, _POLICY, tuple(_record(alias, records[alias]) for alias in sorted(records)))


class NativeSearchRank:
    def __init__(self, constructor: RankConstructor, generation: int,
                 records: Mapping[str, Mapping[str, Any]]) -> None:
        self._aliases = frozenset(records)
        self._native = constructor(build_rank_manifest(generation, records))
        code, accepted = self._native.build_receipt()
        _check(code)
        if accepted != generation:
            raise RuntimeError("native search rank generation mismatch")

    @staticmethod
    def _request(query: RankQuery) -> Query:
        return query.raw, query.lower, query.domain, query.domain_words, query.terms, query.selected

    def _plan(self, receipt: Receipt, query: RankQuery) -> RankPlan:
        code, rows, matches, suggestions = receipt
        _check(code)
        selected = frozenset(query.selected)
        if (not set(matches).issubset(self._aliases) or tuple(sorted(set(matches))) != matches
                or any(row[0] not in selected or row[1] < 0 or not 0 <= row[2] <= 6 for row in (*rows, *suggestions))
                or len({row[0] for row in rows}) != len(rows)
                or len({row[0] for row in suggestions}) != len(suggestions)):
            raise RuntimeError("native search rank returned invalid identities or score")
        return RankPlan(tuple(RankedTool(*row) for row in rows), matches,
                        tuple(RankedTool(*row) for row in suggestions))

    def keywords(self, query: RankQuery) -> RankPlan:
        return self._plan(self._native.keywords(self._request(query)), query)

    def domain(self, query: RankQuery) -> RankPlan:
        return self._plan(self._native.domain_rank(self._request(query)), query)


def native_rank_constructor(module: object) -> RankConstructor:
    binding = cast(NativeRankModule, module)
    try:
        enabled, constructor = binding.EXECUTION_RANK_ENABLED, binding.ExecutionSearchRank
    except AttributeError as exc:
        raise RuntimeError("native rank pilot requires a rank-enabled extension") from exc
    if enabled != 1 or not callable(constructor):
        raise RuntimeError("native rank pilot requires a rank-enabled extension")
    return constructor
