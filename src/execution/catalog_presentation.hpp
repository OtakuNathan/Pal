#pragma once

#include "../include/pal_native/transfer.hpp"
#include "pal_native/utf8_whitespace.hpp"
#include "pal_native/value_swap.hpp"
#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pal::native_v1::execution {
struct CatalogDomainSummary {
    std::string domain;
    std::vector<std::string> aliases;
    std::string description;
    std::uint64_t tool_count = 0;
};
struct CatalogDomainIdentity {
    std::string domain;
    std::uint64_t tool_count = 0;
};
struct CatalogAliasSpelling {
    std::string alias, canonical;
};
struct CatalogPresentationManifest {
    std::vector<CatalogDomainSummary> domains;
    std::vector<CatalogAliasSpelling> aliases;
};
// Interpreter Unicode taxonomy is a compatibility input. The native
// projection never constructs a Python object or runs a Python callback.
using CatalogWordAlnum = bool (*)(std::uint32_t) noexcept;
struct CatalogText {
    std::string value;
};
namespace catalog_text_detail {
inline constexpr bool ascii_word(unsigned char ch) noexcept {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
           ch == '_';
}
inline constexpr bool continuation(unsigned char ch) noexcept {
    return (ch & 0xc0) == 0x80;
}
inline std::size_t scalar_count(std::string_view value) noexcept {
    return static_cast<std::size_t>(std::count_if(
        value.begin(), value.end(), [](unsigned char ch) { return !continuation(ch); }));
}
inline std::string_view prefix(std::string_view value, std::size_t count) noexcept {
    std::size_t end = 0;
    for (std::size_t n = 0; n < count && end < value.size(); ++n)
        (void)utf8::consume_scalar(value, &end);
    return value.substr(0, end);
}
inline bool word_at(std::string_view value, std::size_t position, CatalogWordAlnum alnum) noexcept {
    if (position == value.size())
        return false;
    auto ch = static_cast<unsigned char>(value[position]);
    return ch < 128 ? ascii_word(ch) : alnum(utf8::consume_scalar(value, &position));
}
inline bool word_before(std::string_view value, std::size_t position,
                        CatalogWordAlnum alnum) noexcept {
    if (!position)
        return false;
    auto prev = position - 1;
    while (prev && continuation(static_cast<unsigned char>(value[prev])))
        --prev;
    return word_at(value, prev, alnum);
}
inline bool replace_known(std::string_view value, std::string* scratch,
                          CatalogAliasSpelling const* rule) {
    std::size_t next = 0, literal = 0;
    bool changed = false;
    for (;;) {
        next = value.find(rule->canonical, next);
        if (next == value.npos)
            break;
        auto end = next + rule->canonical.size();
        if ((next && ascii_word(static_cast<unsigned char>(value[next - 1]))) ||
            (end < value.size() && ascii_word(static_cast<unsigned char>(value[end])))) {
            ++next;
            continue;
        }
        if (!changed) {
            scratch->clear();
            scratch->reserve(value.size());
            changed = true;
        }
        scratch->append(value, literal, next - literal);
        *scratch += rule->alias;
        next = end;
        literal = end;
    }
    if (changed) {
        scratch->append(value, literal);
    }
    return changed;
}
inline constexpr std::size_t reserved_prefix(std::string_view tail) noexcept {
    return tail.starts_with("op_") ? 3u : tail.starts_with("intro_") ? 6u : 0u;
}
inline bool has_reserved(std::string_view value) noexcept {
    return value.find("op_") != value.npos || value.find("intro_") != value.npos;
}
inline bool redact_unknown(std::string_view value, std::string* scratch, CatalogWordAlnum alnum) {
    bool changed = false;
    std::size_t literal = 0;
    for (std::size_t n = 0;;) {
        n = value.find_first_of("oi", n);
        if (n == value.npos)
            break;
        // Prefixes are ASCII. A preceding Unicode alphanumeric character
        // suppresses Python's Unicode word boundary, unlike a combining mark.
        auto size = reserved_prefix(std::string_view(value).substr(n));
        if (!size || word_before(value, n, alnum)) {
            ++n;
            continue;
        }
        auto end = n + size;
        while (end < value.size() && ascii_word(static_cast<unsigned char>(value[end])))
            ++end;
        if (end == n + size || word_at(value, end, alnum)) {
            ++n;
            continue;
        }
        if (!changed) {
            scratch->clear();
            scratch->reserve(value.size());
            changed = true;
        }
        scratch->append(value, literal, n - literal);
        *scratch += "[unavailable tool reference]";
        n = end;
        literal = end;
    }
    if (changed) {
        scratch->append(value, literal);
    }
    return changed;
}
inline bool replace_reserved(std::string_view value, std::string* scratch,
                             std::map<std::string, std::string, std::less<>> const* rules) {
    bool changed = false;
    std::size_t literal = 0;
    for (std::size_t n = 0;;) {
        n = value.find_first_of("oi", n);
        if (n == value.npos)
            break;
        auto size = reserved_prefix(std::string_view(value).substr(n));
        if (!size || (n && ascii_word(static_cast<unsigned char>(value[n - 1])))) {
            ++n;
            continue;
        }
        auto end = n + size;
        while (end < value.size() && ascii_word(static_cast<unsigned char>(value[end])))
            ++end;
        auto found = rules->find(std::string_view(value).substr(n, end - n));
        if (found != rules->end()) {
            if (!changed) {
                scratch->clear();
                scratch->reserve(value.size());
                changed = true;
            }
            scratch->append(value, literal, n - literal);
            *scratch += found->second;
            literal = end;
        }
        n = end;
    }
    if (changed) {
        scratch->append(value, literal);
    }
    return changed;
}
}
class CatalogPresentation {
    std::vector<CatalogAliasSpelling> translations_;
    std::map<std::string, std::string, std::less<>> reserved_rules_;
    bool reserved_only_ = true;
    std::map<std::string, std::string, std::less<>> domain_aliases_;
    std::string domain_prompt_;
    std::vector<CatalogDomainSummary> domain_rows_;

  public:
    explicit CatalogPresentation(CatalogPresentationManifest manifest)
        : translations_(std::exchange(manifest.aliases, {})),
          domain_rows_(transfer::move(manifest).domains) {}
    // Validate owner identities before exposing any projection. Alias input
    // preserves publication order to make equal-length sequential rules exact.
    bool compile(std::vector<CatalogDomainIdentity> domains, std::vector<std::string> alias_names) {
        std::ranges::sort(domain_rows_, {}, &CatalogDomainSummary::domain);
        if (domain_rows_.size() != domains.size() || translations_.size() != alias_names.size())
            return false;
        for (std::size_t i = 0; i < domains.size(); ++i) {
            if (domain_rows_[i].domain != domains[i].domain ||
                domain_rows_[i].tool_count != domains[i].tool_count)
                return false;
            domain_aliases_.emplace(domains[i].domain, domains[i].domain);
        }
        if (!domain_rows_.empty())
            domain_prompt_.assign(
                "Available search_tools domains (search filters, not plugin names):");
        for (auto row_it = (domain_rows_).begin(); row_it != (domain_rows_).end(); ++row_it) {
            auto* row = &*row_it;
            domain_prompt_ += "\n- ";
            domain_prompt_ += row->domain;
            if (!row->aliases.empty()) {
                domain_prompt_ += " (also: ";
                for (std::size_t n = 0; n < row->aliases.size(); ++n) {
                    std::string_view alias = row->aliases[n];
                    if (alias.empty())
                        return false;
                    auto [owner, fresh] = domain_aliases_.emplace(alias, row->domain);
                    if (!fresh)
                        return false;
                    if (n >= 8)
                        continue;
                    if (n)
                        domain_prompt_ += ", ";
                    domain_prompt_ += alias;
                }
                domain_prompt_ += ')';
            }
            if (!row->description.empty()) {
                domain_prompt_ += ": ";
                domain_prompt_ += catalog_text_detail::prefix(row->description, 160);
            }
        }
        if (!domain_rows_.empty())
            domain_prompt_ +=
                "\nChoose the domain by the result the user wants. When the inputs are already given, "
                "start with its exposed tool or search_tools(domain=..., query=...). "
                "Use preliminary file or shell inspection only for missing information.";
        std::map<std::string, std::size_t, std::less<>> canonical_positions;
        std::vector<std::string> seen;
        seen.reserve(translations_.size());
        std::size_t index = 0;
        for (auto rule_it = (translations_).begin(); rule_it != (translations_).end(); ++rule_it) {
            auto* rule = &*rule_it;
            if (rule->alias.empty() || rule->alias.size() > 64 || rule->canonical.empty() ||
                rule->alias == rule->canonical ||
                catalog_text_detail::reserved_prefix(rule->alias) ||
                !std::all_of(rule->alias.begin(), rule->alias.end(), [](unsigned char ch) {
                    return catalog_text_detail::ascii_word(ch) || ch == '-';
                }))
                return false;
            seen.push_back(rule->alias);
            auto [pos, fresh] = canonical_positions.emplace(rule->canonical, index++);
            if (!fresh) {
                translations_[pos->second].alias.clear();
                rule->alias.clear();
            }
        }
        std::sort(seen.begin(), seen.end());
        if (seen != alias_names)
            return false;
        auto empty =
            std::ranges::remove(translations_, std::string{}, &CatalogAliasSpelling::alias);
        translations_.erase(empty.begin(), empty.end());
        // For the ordinary canonical namespace, each exact ASCII word is
        // independent and replacement cannot create another reserved name.
        // This proves one lookup per token equivalent to the authored
        // sequential regex rules. Arbitrary legacy canonical spellings and
        // replacement-produced prefixes use the exact ordered algorithm.
        for (auto rule_it = (translations_).begin(); rule_it != (translations_).end(); ++rule_it) {
            auto* rule = &*rule_it;
            if (!catalog_text_detail::reserved_prefix(rule->canonical) ||
                !std::all_of(rule->canonical.begin(), rule->canonical.end(),
                             catalog_text_detail::ascii_word) ||
                catalog_text_detail::has_reserved(rule->alias)) {
                reserved_only_ = false;
                break;
            }
        }
        if (reserved_only_) {
            for (auto rule = translations_.begin(); rule != translations_.end(); ++rule)
                reserved_rules_.emplace(std::exchange(rule->canonical, {}),
                                        std::exchange(rule->alias, {}));
            translations_.clear();
        } else {
            std::ranges::stable_sort(
                translations_,
                [](std::string_view a, std::string_view b) {
                    return catalog_text_detail::scalar_count(a) >
                           catalog_text_detail::scalar_count(b);
                },
                &CatalogAliasSpelling::canonical);
        }

        return true;
    }
    [[nodiscard]] std::vector<CatalogDomainSummary> domain_rows() const {
        return domain_rows_;
    }
    [[nodiscard]] std::string domain_prompt() const {
        return domain_prompt_;
    }
    [[nodiscard]] std::string resolve_domain(std::string normalized) const {
        auto found = domain_aliases_.find(normalized);
        if (found != domain_aliases_.end())
            return found->second;
        return normalized;
    }
    [[nodiscard]] std::optional<std::string> project(std::string value,
                                                     CatalogWordAlnum alnum) const {
        if (reserved_only_ && !catalog_text_detail::has_reserved(value))
            return {};
        std::string scratch;
        bool changed = false;
        if (reserved_only_) {
            if (catalog_text_detail::replace_reserved(value, &scratch, &reserved_rules_)) {
                transfer::swap(value, scratch);
                changed = true;
            }
        } else
            for (auto rule = translations_.cbegin(); rule != translations_.cend(); ++rule) {
                if (catalog_text_detail::replace_known(value, &scratch, &*rule)) {
                    transfer::swap(value, scratch);
                    changed = true;
                }
            }
        if (catalog_text_detail::has_reserved(value) &&
            catalog_text_detail::redact_unknown(value, &scratch, alnum))
            return scratch;
        if (!changed)
            return {};
        return std::optional<std::string>(transfer::move(value));
    }
};
}
