#pragma once
#include "catalog_presentation.hpp"
#include <algorithm>
#include <map>
#include <optional>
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
    std::optional<CatalogPresentationManifest> presentation{};
    std::map<std::string, std::string> domain_aliases{};
    // Host vocabulary reserves names even when an owner isn't mounted. Only
    // aliases of domains present in the final role-specific surface are live.
    std::map<std::string, std::string> vocabulary{};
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
struct CatalogFacets {
    CatalogCode code;
    std::map<std::string, std::size_t> namespaces{}, modules{}, families{};
};
struct CatalogPayload {
    CatalogCode code;
    std::string value;
};
struct CatalogTextProjection {
    CatalogCode code;
    std::string value;
};
struct CatalogDomainBatch {
    CatalogCode code;
    std::vector<CatalogDomainSummary> rows;
};
struct CatalogProjectedText {
    CatalogCode code;
    std::optional<std::string> replacement;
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
    std::map<std::string, std::string> domain_aliases_;
    std::optional<CatalogPresentation> presentation_;
    CatalogCode code_ = CatalogCode::invalid_manifest;
    static bool bound(std::string const& filter, std::string const& value) noexcept {
        return filter.empty() || filter == value;
    }

  public:
    explicit DiscoveryCatalog(CatalogManifest manifest) : generation_(manifest.generation) {
        // Typed presentation is the sole domain authority on new images.
        // The opaque JSON field is reserved for the explicit legacy manifest.
        if (manifest.presentation ? !manifest.domains.empty() : manifest.domains.empty())
            return;
        std::sort(manifest.rows.begin(), manifest.rows.end(),
                  [](auto const& a, auto const& b) { return a.alias < b.alias; });
        std::string previous;
        for (auto& row : manifest.rows) {
            if (row.alias.empty() || row.lower_alias.empty() || row.alias == previous ||
                row.search.empty() || row.contract.empty())
                return;
            previous = row.alias;
            std::sort(row.tags.begin(), row.tags.end());
            row.tags.erase(std::unique(row.tags.begin(), row.tags.end()), row.tags.end());
            if (!row.domain.empty())
                domains_.push_back(row.domain);
        }
        std::sort(domains_.begin(), domains_.end());
        if (manifest.presentation) {
            std::vector<CatalogDomainIdentity> identities;
            for (auto const& domain : domains_) {
                if (identities.empty() || identities.back().domain != domain)
                    identities.push_back({domain, 1});
                else
                    ++identities.back().tool_count;
            }
            std::vector<std::string> aliases;
            aliases.reserve(manifest.rows.size());
            for (auto const& row : manifest.rows)
                aliases.push_back(row.alias);
            CatalogPresentation compiled;
            if (!compiled.compile(std::move(*manifest.presentation), std::move(identities),
                                  std::move(aliases)))
                return;
            presentation_.emplace(std::move(compiled));
        }
        domains_.erase(std::unique(domains_.begin(), domains_.end()), domains_.end());
        for (auto const& [key, owner] : manifest.vocabulary) {
            if (key.empty() || owner.empty())
                return;
            const auto declared = manifest.domain_aliases.find(key);
            if (declared != manifest.domain_aliases.end() && declared->second != owner)
                return;
            if (key == owner)
                continue;
            if (std::binary_search(domains_.begin(), domains_.end(), key))
                return;
            if (std::binary_search(domains_.begin(), domains_.end(), owner))
                manifest.domain_aliases.emplace(key, owner);
        }
        for (auto const& [key, owner] : manifest.domain_aliases)
            if (key.empty() || std::binary_search(domains_.begin(), domains_.end(), key) ||
                !std::binary_search(domains_.begin(), domains_.end(), owner))
                return;
        domain_aliases_ = std::move(manifest.domain_aliases);
        rows_ = std::move(manifest.rows);
        domains_json_ = std::move(manifest.domains);
        code_ = CatalogCode::ok;
    }
    CatalogBuild build_receipt() const noexcept {
        return {code_, generation_};
    }
    [[nodiscard]] std::string search_owner(std::string domain) const {
        if (std::binary_search(domains_.begin(), domains_.end(), domain))
            return domain;
        std::string key;
        bool separator = false;
        for (char c : domain) {
            if (c == '_' || c == '-' || c == ' ' || (c >= '\t' && c <= '\r')) {
                separator = !key.empty();
                continue;
            }
            if (separator)
                key += ' ';
            key += c;
            separator = false;
        }
        if (key.empty())
            return domain;
        auto owner = domain_aliases_.find(key);
        return owner == domain_aliases_.end() ? key : owner->second;
    }
    CatalogSelection select(CatalogQuery query) const {
        if (code_ != CatalogCode::ok)
            return {code_, {}, {}, {}};
        std::sort(query.tags.begin(), query.tags.end());
        query.tags.erase(std::unique(query.tags.begin(), query.tags.end()), query.tags.end());
        CatalogSelection result{code_, {}, domains_, {}};
        result.selected.reserve(rows_.size());
        for (auto const& row : rows_) {
            if (!query.lower_query.empty() && result.exact_alias.empty() &&
                query.lower_query == row.lower_alias)
                result.exact_alias = row.alias;
            if (bound(query.domain, row.domain) && bound(query.name_space, row.name_space) &&
                bound(query.family, row.family) && bound(query.module, row.module) &&
                std::includes(row.tags.begin(), row.tags.end(), query.tags.begin(),
                              query.tags.end()))
                result.selected.push_back(row.alias);
        }
        return result;
    }
    [[nodiscard]] CatalogFacets facets(std::vector<std::string> aliases) const {
        if (code_ != CatalogCode::ok)
            return {code_};
        std::sort(aliases.begin(), aliases.end());
        aliases.erase(std::unique(aliases.begin(), aliases.end()), aliases.end());
        CatalogFacets result{code_};
        auto row = rows_.begin();
        for (auto const& alias : aliases) {
            row = std::lower_bound(row, rows_.end(), alias, [](auto const& item, auto const& name) {
                return item.alias < name;
            });
            if (row == rows_.end() || row->alias != alias)
                return {CatalogCode::missing};
            if (!row->name_space.empty())
                ++result.namespaces[row->name_space];
            if (!row->module.empty())
                ++result.modules[row->module];
            if (!row->family.empty())
                ++result.families[row->family];
        }
        return result;
    }
    CatalogPayload payload(std::string const& alias, int kind) const {
        if (code_ != CatalogCode::ok)
            return {code_, {}};
        auto view = static_cast<CatalogView>(kind);
        if (view == CatalogView::domains) {
            if (!alias.empty())
                return {CatalogCode::invalid_request, {}};
            if (presentation_)
                return {CatalogCode::missing, {}};
            return {code_, domains_json_};
        }
        if (view != CatalogView::search && view != CatalogView::provider &&
            view != CatalogView::contract)
            return {CatalogCode::invalid_request, {}};
        auto found =
            std::lower_bound(rows_.begin(), rows_.end(), alias,
                             [](auto const& row, auto const& name) { return row.alias < name; });
        if (found == rows_.end() || found->alias != alias)
            return {CatalogCode::missing, {}};
        auto const& value = view == CatalogView::search     ? found->search
                            : view == CatalogView::provider ? found->provider
                                                            : found->contract;
        if (value.empty())
            return {CatalogCode::missing, {}};
        return {code_, value};
    }
    [[nodiscard]] CatalogDomainBatch domain_rows() const {
        if (code_ != CatalogCode::ok)
            return {code_, {}};
        if (!presentation_)
            return {CatalogCode::missing, {}};
        return {code_, presentation_->domain_rows()};
    }
    [[nodiscard]] CatalogTextProjection domain_prompt() const {
        if (code_ != CatalogCode::ok)
            return {code_, {}};
        if (!presentation_)
            return {CatalogCode::missing, {}};
        return {code_, presentation_->domain_prompt()};
    }
    [[nodiscard]] CatalogTextProjection resolve_domain(CatalogText text) const {
        if (code_ != CatalogCode::ok)
            return {code_, {}};
        if (!presentation_)
            return {CatalogCode::missing, {}};
        return {code_, presentation_->resolve_domain(std::move(text.value))};
    }
    [[nodiscard]] CatalogProjectedText project_text(CatalogText text,
                                                    CatalogWordAlnum alnum) const {
        if (code_ != CatalogCode::ok)
            return {code_, {}};
        if (!presentation_ || !alnum)
            return {CatalogCode::invalid_request, {}};
        return {code_, presentation_->project(std::move(text.value), alnum)};
    }
    CatalogBatch provider_batch() const {
        CatalogBatch result{code_, {}};
        if (code_ != CatalogCode::ok)
            return result;
        for (auto const& row : rows_)
            if (!row.provider.empty())
                result.values.push_back(row.provider);
        return result;
    }
};
}
