#pragma once
#include "../include/pal_native/drain.hpp"
#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include "../include/pal_native/thread_affinity.hpp"
#include "../include/pal_native/transfer.hpp"
#include <utility>
#include <string_view>
#include <lease/lease.hpp>
#include <vector>
#define SM_DEF "port_name_relation.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::kernel {
using PortNameRelation = jacquard::PortNameRelation;
enum class PortCode { ok, invalid, conflict, foreign_owner };
struct PortBinding {
    std::string name;
    std::uint64_t token = 0;
    bool operator==(PortBinding other) const noexcept {
        return token == other.token && name == other.name;
    }
};
struct PortBatch {
    std::vector<PortBinding> rows;
};
struct PortLookup {
    PortCode code = PortCode::ok;
    std::uint64_t contract = 0, payload = 0;
};
struct PortChange {
    std::string name;
    std::uint64_t previous = 0, current = 0;
};
struct PortReceipt {
    PortCode code = PortCode::ok;
    std::vector<PortChange> changes{};
};
struct PortView {
    PortCode code = PortCode::ok;
    std::vector<PortBinding> rows{};
};
inline std::optional<PortNameRelation::State>
port_name_target(PortNameRelation::State relation, PortNameRelation::Event event) noexcept {
    auto edges = PortNameRelation::edges();
    for (std::size_t i = 0; i < PortNameRelation::kNumEdges; ++i)
        if (edges[i].from == relation && edges[i].event == event)
            return edges[i].to;
    return {};
}

// Contract and payload IDs identify bindings at the language boundary,
// without retaining a language object or knowing what service implements it.
template <bool resident_affine> class PortRoster final {
    using S = PortNameRelation::State;
    using E = PortNameRelation::Event;
    const ThreadAffinity owner_{};
    std::map<std::string, std::uint64_t, std::less<>> contracts_;
    std::vector<PortBinding> bindings_;
    bool on_owner() const noexcept {
        if constexpr (resident_affine)
            return owner_.here();
        return true;
    }
    static bool valid_name(std::string_view name) noexcept {
        return name.find('\0') == name.npos;
    }
    static S relation(std::vector<PortBinding>::const_iterator at,
                      std::vector<PortBinding>::const_iterator end, std::uint64_t token) noexcept {
        return at == end ? S::Vacant : at->token == token ? S::Self : S::Other;
    }

  public:
    PortRoster() = default;
    PortRoster(PortRoster const&) = delete;
    PortRoster& operator=(PortRoster const&) = delete;
    [[nodiscard]] PortLookup lookup(std::string name) const {
        if (!on_owner())
            return {PortCode::foreign_owner};
        auto contract = contracts_.find(name);
        auto binding = std::ranges::find(bindings_, name, &PortBinding::name);
        return {PortCode::ok, contract == contracts_.end() ? 0 : contract->second,
                binding == bindings_.end() ? 0 : binding->token};
    }
    [[nodiscard]] PortLookup declare(PortBinding value) {
        if (!on_owner())
            return {PortCode::foreign_owner};
        if (!valid_name(value.name) || !value.token)
            return {PortCode::invalid};
        auto received = lookup(value.name);
        if (received.contract && received.contract != value.token)
            return {PortCode::conflict, received.contract, received.payload};
        if (!received.contract)
            contracts_.emplace(std::exchange(value.name, {}), value.token);
        received.contract = value.token;
        return received;
    }
    [[nodiscard]] PortReceipt publish(PortBatch batch) {
        if (!on_owner())
            return {PortCode::foreign_owner};
        std::set<std::string, std::less<>> names;
        std::set<std::uint64_t> tokens;
        // Validate the entire candidate before touching the committed roster.
        for (auto row_it = (batch.rows).begin(); row_it != (batch.rows).end(); ++row_it) {
            auto* row = &*row_it;
            if (!valid_name(row->name) || !row->token || !names.insert(row->name).second ||
                !tokens.insert(row->token).second)
                return {PortCode::invalid};
            auto occupied = std::ranges::find(bindings_, row->token, &PortBinding::token);
            if (occupied != bindings_.end() && occupied->name != row->name)
                return {PortCode::conflict};
        }
        auto candidate = bindings_;
        PortReceipt result;
        result.changes.reserve(batch.rows.size());
        for (auto row : transfer::Drain{transfer::move(batch).rows}) {
            auto at = std::ranges::find(candidate, row.name, &PortBinding::name);
            auto before = relation(at, candidate.end(), row.token);
            if (port_name_target(before, E::Publish) != S::Self)
                return {PortCode::invalid};
            result.changes.push_back({row.name, at == candidate.end() ? 0 : at->token, row.token});
            if (at == candidate.end())
                candidate.push_back(transfer::move(row));
            else
                at->token = row.token;
        }
        lease::access::make_rw(bindings_).assign(transfer::move(candidate));
        return result;
    }
    [[nodiscard]] PortReceipt withdraw(PortBatch batch) {
        if (!on_owner())
            return {PortCode::foreign_owner};
        std::set<std::string, std::less<>> names;
        for (auto row = batch.rows.cbegin(); row != batch.rows.cend(); ++row)
            if (!valid_name(row->name) || !names.insert(row->name).second)
                return {PortCode::invalid};
        auto candidate = bindings_;
        PortReceipt result;
        result.changes.reserve(batch.rows.size());
        for (auto row : transfer::Drain{transfer::move(batch).rows}) {
            auto at = std::ranges::find(candidate, row.name, &PortBinding::name);
            auto before = relation(at, candidate.end(), row.token);
            auto target = port_name_target(before, E::Withdraw);
            if (!target)
                return {PortCode::invalid};
            if (before == S::Self && *target == S::Vacant) {
                result.changes.push_back({row.name, at->token, 0});
                candidate.erase(at);
            }
        }
        lease::access::make_rw(bindings_).assign(transfer::move(candidate));
        return result;
    }
    [[nodiscard]] PortView read() const {
        if (!on_owner())
            return {PortCode::foreign_owner};
        return {PortCode::ok, bindings_};
    }
};

using ResidentPortRoster = PortRoster<true>;
using SerializedPortRoster = PortRoster<false>;
}
