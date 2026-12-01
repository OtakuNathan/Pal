"""Generation-owned discovery projections; queries never grant invocation authority."""
from __future__ import annotations

from dataclasses import dataclass
from typing import Any, Callable, Mapping, Protocol, TypeAlias
from pal.execution.search_rank_contract import SearchRankPort


INDEX_FIELDS = frozenset({
    "search_objects", "search_terms", "search_auxiliary_terms", "search_term_rules",
    "search_scope_terms", "search_intents", "search_domain_aliases", "search_domain_description",
})


@dataclass(frozen=True, slots=True)
class CatalogQuery:
    domain: str
    namespace: str
    family: str
    module_id: str
    lower_query: str
    tags: tuple[str, ...]


@dataclass(frozen=True, slots=True)
class CatalogSelection:
    aliases: tuple[str, ...]
    domains: tuple[str, ...]
    exact_alias: str | None


CatalogRecords: TypeAlias = Mapping[str, Mapping[str, Any]]


class DiscoveryCatalogPort(Protocol):
    @property
    def ranker(self) -> SearchRankPort | None: ...
    @property
    def lexical_records(self) -> CatalogRecords: ...
    @property
    def search_records(self) -> CatalogRecords: ...
    @property
    def provider_specs(self) -> CatalogRecords: ...
    def select(self, query: CatalogQuery) -> CatalogSelection: ...
    def read_tool(self, alias: str) -> dict[str, Any] | None: ...
    def provider_contracts(self) -> list[dict[str, Any]]: ...
    def domain_catalog(self) -> Mapping[str, Any]: ...


CatalogFactory: TypeAlias = Callable[
    [int, CatalogRecords, CatalogRecords, CatalogRecords, CatalogRecords], DiscoveryCatalogPort
]
