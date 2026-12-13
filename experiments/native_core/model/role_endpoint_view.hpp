#pragma once
#include "request_policy.hpp"
#include "exact_magnitude.hpp"
#include <map>

namespace pal::native_v1::model::role_endpoint_view {
inline constexpr unsigned contract_version = 1;
enum class Code { ok, invalid };
enum class Limit { none, output, context };
struct Row {
    std::string identity;
    bool vision{};
    std::optional<std::uint64_t> output, context;
};
struct Rows {
    std::vector<Row> values;
};
struct Route {
    Code code = Code::ok;
    std::optional<std::size_t> index;
    Limit limit = Limit::none;
};
struct Query {
    std::string identity;
    std::optional<std::uint64_t> requested;
    std::uint64_t fallback{};
};
struct Budget {
    Code code = Code::ok;
    std::uint64_t value{};
};

// Assignment overrides differ from generation budgets: they may exceed
// uint64 and are capped only by context_window, not the old output limit.
// Canonical hexadecimal magnitudes keep the exact integer in the facade.
inline constexpr unsigned override_contract_version = 1;
enum class OverrideSource { unchanged, requested, context };
struct OverrideInput {
    bool valid = true;
    std::string requested, context;
};
struct OverrideReceipt {
    Code code = Code::ok;
    OverrideSource source = OverrideSource::unchanged;
};
inline OverrideReceipt select_override(OverrideInput value) noexcept {
    if (!value.valid || !exact_magnitude::valid(value.requested) ||
        !exact_magnitude::valid(value.context))
        return {Code::invalid};
    if (value.requested.empty())
        return {};
    if (!value.context.empty() && exact_magnitude::less(value.context, value.requested))
        return {Code::ok, OverrideSource::context};
    return {Code::ok, OverrideSource::requested};
}

// The role/Manager's detached, immutable enabled catalogue projection.
// Neither model selection mutation nor provider submission lives here.
class Owner final {
    bool valid_ = false;
    std::map<std::string, std::size_t, std::less<>> by_id_;
    std::vector<Row> rows_;

  public:
    Owner(unsigned version, Rows rows) {
        if (version != contract_version)
            return;
        std::map<std::string, std::size_t, std::less<>> index;
        for (std::size_t i = 0; i < rows.values.size(); ++i) {
            auto const& row = rows.values[i];
            if (row.identity.empty() || row.identity.find('\0') != row.identity.npos ||
                (row.output && !*row.output) || (row.context && !*row.context) ||
                !index.emplace(row.identity, i).second)
                return;
        }
        rows_ = std::move(rows.values);
        by_id_ = std::move(index);
        valid_ = true;
    }
    Code status() const noexcept {
        return valid_ ? Code::ok : Code::invalid;
    }
    Route lookup(std::string identity, bool vision) const {
        if (!valid_)
            return {Code::invalid};
        auto found = by_id_.find(identity);
        if (found == by_id_.end())
            return {};
        auto const& row = rows_[found->second];
        if (vision && !row.vision)
            return {};
        return {Code::ok, found->second,
                row.output    ? Limit::output
                : row.context ? Limit::context
                              : Limit::none};
    }
    Budget output(Query query) const {
        auto route = lookup(std::move(query.identity), false);
        if (route.code != Code::ok)
            return {route.code};
        std::optional<std::uint64_t> limit;
        if (route.index) {
            auto const& row = rows_[*route.index];
            limit = row.output ? row.output : row.context;
        }
        auto budget = policy::output_budget(limit, query.requested, query.fallback);
        return budget ? Budget{Code::ok, *budget} : Budget{Code::invalid};
    }
};
}
