"""Typed, generation-local search rank relations; no invocation authority."""
from __future__ import annotations
from dataclasses import dataclass
from typing import Protocol


@dataclass(frozen=True, slots=True)
class RankQuery:
    raw: str
    lower: str
    domain: str
    domain_words: tuple[str, ...]
    terms: tuple[str, ...]
    selected: tuple[str, ...]


@dataclass(frozen=True, slots=True)
class RankedTool:
    alias: str
    score: int
    tier: int
    matched: tuple[str, ...]
    unmatched: tuple[str, ...]
    show_evidence: bool
    sources: tuple[str, ...]


@dataclass(frozen=True, slots=True)
class RankPlan:
    rows: tuple[RankedTool, ...]
    query_matches: tuple[str, ...]
    suggestions: tuple[RankedTool, ...]


class SearchRankPort(Protocol):
    def keywords(self, query: RankQuery) -> RankPlan: ...
    def domain(self, query: RankQuery) -> RankPlan: ...
