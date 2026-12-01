#pragma once
#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace pal::native_v1::execution {
// Opaque, author-compiled JSON projections are data, never executable code.
// The catalog owns them and the immutable routing/filter facts for one revision.
enum class CatalogCode { ok = 0, invalid_manifest, missing, invalid_request };
enum class CatalogView { search = 1, provider, contract, domains };
struct CatalogRow {
  std::string alias, lower_alias, domain, name_space, family, module;
  std::vector<std::string> tags;
  std::string search, provider, contract;
};
struct CatalogManifest {
  std::uint64_t generation;
  std::vector<CatalogRow> rows;
  std::string domains;
};
struct CatalogBuild {
  CatalogCode code;
  std::uint64_t generation;
};
struct CatalogQuery {
  std::string domain, name_space, family, module, lower_query;
  std::vector<std::string> tags;
};
struct CatalogSelection {
  CatalogCode code;
  std::vector<std::string> selected, domains;
  std::string exact_alias;
};
struct CatalogPayload {
  CatalogCode code;
  std::string value;
};
struct CatalogBatch {
  CatalogCode code;
  std::vector<std::string> values;
};
class DiscoveryCatalog {
  std::uint64_t generation_;
  std::vector<CatalogRow> rows_;
  std::string domains_json_;
  std::vector<std::string> domains_;
  CatalogCode code_ = CatalogCode::invalid_manifest;
  static bool bound(std::string const& filter, std::string const& value) noexcept { return filter.empty() || filter == value; }

public:
  explicit DiscoveryCatalog(CatalogManifest manifest) : generation_(manifest.generation) {
    if(manifest.domains.empty()) return;
    std::sort(manifest.rows.begin(), manifest.rows.end(), [](auto const& a, auto const& b) { return a.alias < b.alias; });
    std::string previous;
    for(auto& row : manifest.rows) {
      if(row.alias.empty() || row.lower_alias.empty() || row.alias == previous || row.search.empty() || row.contract.empty()) return;
      previous = row.alias;
      std::sort(row.tags.begin(), row.tags.end());
      row.tags.erase(std::unique(row.tags.begin(), row.tags.end()), row.tags.end());
      if(!row.domain.empty()) domains_.push_back(row.domain);
    }
    std::sort(domains_.begin(), domains_.end());
    domains_.erase(std::unique(domains_.begin(), domains_.end()), domains_.end());
    rows_ = std::move(manifest.rows);
    domains_json_ = std::move(manifest.domains);
    code_ = CatalogCode::ok;
  }
  CatalogBuild build_receipt() const noexcept { return {code_, generation_}; }
  CatalogSelection select(CatalogQuery query) const {
    if(code_ != CatalogCode::ok) return {code_, {}, {}, {}};
    std::sort(query.tags.begin(), query.tags.end());
    query.tags.erase(std::unique(query.tags.begin(), query.tags.end()), query.tags.end());
    CatalogSelection result{code_, {}, domains_, {}};
    result.selected.reserve(rows_.size());
    for(auto const& row : rows_) {
      if(!query.lower_query.empty() && result.exact_alias.empty() && query.lower_query == row.lower_alias) result.exact_alias = row.alias;
      if(bound(query.domain, row.domain) && bound(query.name_space, row.name_space) && bound(query.family, row.family) && bound(query.module, row.module) &&
         std::includes(row.tags.begin(), row.tags.end(), query.tags.begin(), query.tags.end()))
        result.selected.push_back(row.alias);
    }
    return result;
  }
  CatalogPayload payload(std::string const& alias, int kind) const {
    if(code_ != CatalogCode::ok) return {code_, {}};
    auto view = static_cast<CatalogView>(kind);
    if(view == CatalogView::domains) return alias.empty() ? CatalogPayload{code_, domains_json_} : CatalogPayload{CatalogCode::invalid_request, {}};
    if(view != CatalogView::search && view != CatalogView::provider && view != CatalogView::contract) return {CatalogCode::invalid_request, {}};
    auto found = std::lower_bound(rows_.begin(), rows_.end(), alias, [](auto const& row, auto const& name) { return row.alias < name; });
    if(found == rows_.end() || found->alias != alias) return {CatalogCode::missing, {}};
    auto const& value = view == CatalogView::search ? found->search : view == CatalogView::provider ? found->provider : found->contract;
    if(value.empty()) return {CatalogCode::missing, {}};
    return {code_, value};
  }
  CatalogBatch provider_batch() const {
    CatalogBatch result{code_, {}};
    if(code_ != CatalogCode::ok) return result;
    for(auto const& row : rows_)
      if(!row.provider.empty()) result.values.push_back(row.provider);
    return result;
  }
};
}
