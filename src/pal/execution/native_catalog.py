"""Portal owner for immutable discovery/schema projections.

The Python author compiler prepares a candidate once. The native catalog holds
its full public payloads; only the lexical metadata needed by the existing
Jieba/purpose ranker is retained on the compatibility side.
"""
from __future__ import annotations

import json
from collections.abc import Iterator, Mapping
from enum import IntEnum
from types import MappingProxyType
from typing import Any, Callable, Protocol, TypeAlias, cast

from pal.execution.discovery_catalog import CatalogFactory, CatalogQuery, CatalogRecords, CatalogSelection, INDEX_FIELDS
from pal.execution.immutable_values import _deep_freeze
from pal.execution.native_search_rank import NativeSearchRank, RankConstructor, native_rank_constructor
from pal.execution.search_rank_contract import SearchRankPort

Row: TypeAlias = tuple[str, str, str, str, str, str, tuple[str, ...], str, str, str]
DomainRow: TypeAlias = tuple[str, tuple[str, ...], str, int]
Presentation: TypeAlias = tuple[tuple[DomainRow, ...], tuple[tuple[str, str], ...]]
Manifest: TypeAlias = tuple[int, tuple[Row, ...], str] | tuple[int, tuple[Row, ...], str, Presentation]
Query: TypeAlias = tuple[str, str, str, str, str, tuple[str, ...]]
_TUPLE_FIELDS = INDEX_FIELDS - {"search_term_rules", "search_domain_description"}
_LABEL_FIELDS = {"alias", "domain", "namespace", "family", "module_id", "tags", "purpose"}
_LEXICAL_FIELDS = INDEX_FIELDS | _LABEL_FIELDS


class CatalogCode(IntEnum):
    OK = 0
    INVALID_MANIFEST = 1
    MISSING = 2
    INVALID_REQUEST = 3


class CatalogView(IntEnum):
    SEARCH = 1
    PROVIDER = 2
    CONTRACT = 3
    DOMAINS = 4


class CatalogError(RuntimeError):
    def __init__(self, code: CatalogCode) -> None:
        super().__init__(f"native discovery catalog: {code.name.lower()}")
        self.code = code


class NativeCatalogBinding(Protocol):
    def build_receipt(self) -> tuple[int, int]: ...
    def select(self, facts: Query) -> tuple[int, tuple[str, ...], tuple[str, ...], str]: ...
    def payload(self, alias: str, kind: int) -> tuple[int, str]: ...
    def provider_batch(self) -> tuple[int, tuple[str, ...]]: ...
    def domain_rows(self) -> tuple[int, tuple[DomainRow, ...]]: ...
    def domain_prompt(self) -> tuple[int, str]: ...
    def resolve_domain(self, value: str) -> tuple[int, str]: ...
    def project_text(self, value: str) -> tuple[int, str | None]: ...


class NativeCatalogModule(Protocol):
    EXECUTION_CATALOG_ENABLED: int
    EXECUTION_CATALOG_PRESENTATION_ENABLED: int
    ExecutionCatalog: Callable[[Manifest], NativeCatalogBinding]


def _code(value: int, *, missing: bool = False) -> CatalogCode:
    try:
        code = CatalogCode(value)
    except ValueError as exc:
        raise RuntimeError("unknown native discovery catalog status") from exc
    if code is not CatalogCode.OK and not (missing and code is CatalogCode.MISSING):
        raise CatalogError(code)
    return code


def _encode(value: Mapping[str, Any]) -> str:
    # ASCII escapes also preserve lone surrogate data in authored JSON.
    return json.dumps(dict(value), ensure_ascii=True, separators=(",", ":"))


def _decode(value: str, view: CatalogView) -> dict[str, Any]:
    decoded = json.loads(value)
    if not isinstance(decoded, dict):
        raise RuntimeError("native discovery catalog payload is not a mapping")
    if view is CatalogView.SEARCH:
        for key in _TUPLE_FIELDS & decoded.keys():
            decoded[key] = tuple(decoded[key])
    return cast(dict[str, Any], _deep_freeze(decoded))


def _payload(binding: NativeCatalogBinding, alias: str, view: CatalogView) -> dict[str, Any] | None:
    raw_code, value = binding.payload(alias, int(view))
    code = _code(raw_code, missing=True)
    if code is CatalogCode.MISSING:
        if value:
            raise RuntimeError("native missing catalog payload carries data")
        return None
    decoded = _decode(value, view)
    if view in {CatalogView.SEARCH, CatalogView.CONTRACT} and decoded.get("alias") != alias:
        raise RuntimeError("native discovery payload alias mismatch")
    if view is CatalogView.PROVIDER and decoded.get("function", {}).get("name") != alias:
        raise RuntimeError("native provider payload alias mismatch")
    return decoded


class _CatalogMapping(Mapping[str, Mapping[str, Any]]):
    def __init__(self, keys: tuple[str, ...], binding: NativeCatalogBinding, view: CatalogView) -> None:
        self._keys = keys
        self._key_set = frozenset(keys)
        self._binding = binding
        self._view = view
        self._provider_views: Mapping[str, Mapping[str, Any]] | None = None

    def __iter__(self) -> Iterator[str]:
        return iter(self._keys)

    def __len__(self) -> int:
        return len(self._keys)

    def __contains__(self, key: object) -> bool:
        return key in self._key_set

    def __getitem__(self, key: str) -> Mapping[str, Any]:
        if key not in self._key_set:
            raise KeyError(key)
        if self._provider_views is not None:
            return self._provider_views[key]
        data = _payload(self._binding, key, self._view)
        if data is None:
            raise RuntimeError("native discovery catalog lost a published projection")
        return data

    def provider_contracts(self) -> list[dict[str, Any]]:
        if self._view is not CatalogView.PROVIDER:
            raise RuntimeError("provider batch requested from a non-provider view")
        views = self._provider_views
        if views is None:
            code, values = self._binding.provider_batch()
            _code(code)
            decoded = [_decode(value, CatalogView.PROVIDER) for value in values]
            names = tuple(value["function"]["name"] for value in decoded)
            if names != self._keys:
                raise RuntimeError("native provider batch identity mismatch")
            # Only the Python model path needs these immutable views. Publish
            # the complete validated cache at once; a failed receipt cannot
            # create a partial or alternate schema authority. Concurrent
            # compatibility readers may prepare the same value independently.
            views = MappingProxyType(dict(zip(self._keys, decoded, strict=True)))
            self._provider_views = views
        return [dict(value) for value in views.values()]

    def __repr__(self) -> str:
        return repr(dict(self))


class NativeDiscoveryCatalog:
    def __init__(self, constructor: Callable[[Manifest], NativeCatalogBinding], generation: int,
                 records: CatalogRecords, provider_specs: CatalogRecords, contracts: CatalogRecords,
                 domains: CatalogRecords, rank_constructor: RankConstructor | None = None, *,
                 aliases_to_canonical: Mapping[str, str] | None = None, presentation: bool = False) -> None:
        aliases = tuple(sorted(records))
        if set(contracts) != set(aliases) or not set(provider_specs).issubset(aliases):
            raise CatalogError(CatalogCode.INVALID_MANIFEST)
        rows: tuple[Row, ...] = tuple(
            (alias, alias.lower(), str(record["domain"]), str(record["namespace"]).lower(),
             str(record["family"]).lower(), str(record["module_id"]).lower(),
             tuple(str(tag).lower() for tag in record["tags"]), _encode(record),
             _encode(provider_specs[alias]) if alias in provider_specs else "", _encode(contracts[alias]))
            for alias in aliases for record in (records[alias],)
        )
        self._presentation = presentation and aliases_to_canonical is not None
        manifest: Manifest
        if self._presentation:
            assert aliases_to_canonical is not None
            authored: Presentation = (tuple((domain, tuple(entry["aliases"]), str(entry["description"]), int(entry["tool_count"]))
                                            for domain, entry in domains.items()),
                                       tuple(aliases_to_canonical.items()))
            manifest = (generation, rows, "", authored)
        else:
            manifest = (generation, rows, _encode(domains))
        self._native = constructor(manifest)
        status, accepted = self._native.build_receipt()
        _code(status)
        if accepted != generation:
            raise RuntimeError("native discovery catalog generation mismatch")
        self._domain_prompt: str | None = None
        if self._presentation:
            code, self._domain_prompt = self._native.domain_prompt()
            _code(code)
        self._ranker = NativeSearchRank(rank_constructor, generation, records) if rank_constructor is not None else None
        fields = _LABEL_FIELDS if self._ranker is not None else _LEXICAL_FIELDS
        self._lexical: CatalogRecords = MappingProxyType({
            alias: _deep_freeze({key: value for key, value in records[alias].items() if key in fields})
            for alias in aliases
        })
        self._search = _CatalogMapping(aliases, self._native, CatalogView.SEARCH)
        self._providers = _CatalogMapping(tuple(sorted(provider_specs)), self._native, CatalogView.PROVIDER)

    @property
    def ranker(self) -> SearchRankPort | None:
        return self._ranker

    @property
    def lexical_records(self) -> CatalogRecords:
        return self._lexical

    @property
    def search_records(self) -> CatalogRecords:
        return self._search

    @property
    def provider_specs(self) -> CatalogRecords:
        return self._providers

    def select(self, query: CatalogQuery) -> CatalogSelection:
        code, selected, domains, exact = self._native.select((
            query.domain, query.namespace, query.family, query.module_id, query.lower_query, query.tags,
        ))
        _code(code)
        if (any(alias not in self._lexical for alias in selected) or tuple(sorted(set(selected))) != selected
                or (exact and exact not in self._lexical) or tuple(sorted(set(domains))) != domains):
            raise RuntimeError("native discovery selection has invalid identities")
        return CatalogSelection(selected, domains, exact or None)

    def read_tool(self, alias: str) -> dict[str, Any] | None:
        value = _payload(self._native, alias, CatalogView.CONTRACT)
        if (value is not None) != (alias in self._lexical):
            raise RuntimeError("native read contract membership mismatch")
        return dict(value) if value is not None else None

    def provider_contracts(self) -> list[dict[str, Any]]:
        return self._providers.provider_contracts()

    def domain_catalog(self) -> Mapping[str, Any]:
        if self._presentation:
            code, rows = self._native.domain_rows()
            _code(code)
            names = tuple(row[0] for row in rows)
            if names != tuple(sorted(set(names))) or any(not name or count < 1 for name, _, _, count in rows):
                raise RuntimeError("native domain catalog receipt is inconsistent")
            return cast(Mapping[str, Any], _deep_freeze({
                name: {"aliases": list(aliases), "description": description, "tool_count": count}
                for name, aliases, description, count in rows
            }))
        value = _payload(self._native, "", CatalogView.DOMAINS)
        if value is None:
            raise RuntimeError("native discovery domain catalog missing")
        return value

    def domain_prompt(self) -> str | None:
        return self._domain_prompt

    def resolve_domain(self, normalized: str) -> str | None:
        if not self._presentation:
            return None
        code, value = self._native.resolve_domain(normalized)
        _code(code)
        return value

    def project_text(self, value: str) -> str | None:
        if not self._presentation:
            return None
        code, projected = self._native.project_text(value)
        _code(code)
        return value if projected is None else projected


def native_catalog_factory(module: object, *, rank: bool = False) -> CatalogFactory:
    binding = cast(NativeCatalogModule, module)
    try:
        enabled, constructor = binding.EXECUTION_CATALOG_ENABLED, binding.ExecutionCatalog
    except AttributeError as exc:
        raise RuntimeError("native catalog pilot requires a catalog-enabled extension") from exc
    if enabled != 1 or not callable(constructor):
        raise RuntimeError("native catalog pilot requires a catalog-enabled extension")
    rank_constructor = native_rank_constructor(module) if rank else None
    try:
        presentation = binding.EXECUTION_CATALOG_PRESENTATION_ENABLED == 1
    except AttributeError:
        presentation = False

    def make(generation: int, records: CatalogRecords, specs: CatalogRecords, contracts: CatalogRecords,
             domains: CatalogRecords, aliases: Mapping[str, str] | None = None, /) -> NativeDiscoveryCatalog:
        return NativeDiscoveryCatalog(constructor, generation, records, specs, contracts, domains, rank_constructor,
                                      aliases_to_canonical=aliases, presentation=presentation)
    return make
