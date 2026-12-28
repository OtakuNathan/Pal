#pragma once
#include "pal_native/text_trim.hpp"
#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#define SM_DEF "module_lifecycle_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::kernel::lifecycle {
using Number = std::uint64_t;
using Phase = jacquard::ModuleLifecyclePhase;
enum class Code { ok, invalid, busy, stale, exhausted, foreign_owner };
enum class Action { detach, reattach };
struct OwnerBinding {
    std::string id;
    Number token{};
};
struct ModuleBinding {
    std::string module, owner;
};
struct Route {
    Code code = Code::ok;
    Number ticket{};
    bool direct{};
    std::vector<OwnerBinding> candidates{};
};
struct Request {
    Action action;
    std::string module, normalized;
};
struct Match {
    Number owner{};
    bool matched{};
};
struct Resolution {
    Number ticket{};
    std::vector<Match> rows;
};
struct Call {
    Code code = Code::ok;
    Number ticket{}, owner{};
    std::string owner_id{};
};
struct Receipt {
    Number ticket{}, owner{};
    std::string module, owner_id, status;
};
struct Ticket {
    Number value{};
};
struct View {
    Code code = Code::ok;
    std::vector<OwnerBinding> owners{};
    std::vector<ModuleBinding> bindings{};
    std::vector<std::string> detached{};
    std::vector<Number> retained{};
};

inline std::optional<Phase::State> lifecycle_target(Phase::State source,
                                                    Phase::Event event) noexcept {
    auto edges = Phase::edges();
    for (std::size_t i = 0; i < Phase::kNumEdges; ++i)
        if (edges[i].from == source && edges[i].event == event)
            return edges[i].to;
    return {};
}

template <bool resident_affine> class Directory final {
    using S = Phase::State;
    using E = Phase::Event;
    struct Operation {
        Request request;
        Route route;
        S phase = S::Resolving;
        OwnerBinding selected{};
    };
    const std::thread::id owner_ = std::this_thread::get_id();
    Number next_ = 1;
    std::vector<OwnerBinding> owners_;
    std::vector<ModuleBinding> bindings_;
    std::set<std::string, std::less<>> detached_;
    std::map<Number, Operation> active_;
    bool on_owner() const noexcept {
        if constexpr (resident_affine)
            return owner_ == std::this_thread::get_id();
        return true;
    }
    static bool valid(std::string const& value) noexcept {
        return !value.empty() && value.find('\0') == value.npos;
    }
    Route route_value(std::string const& module) const {
        if (module.empty())
            return {};
        auto bound = std::ranges::find(bindings_, module, &ModuleBinding::module);
        if (bound != bindings_.end()) {
            auto owner = std::ranges::find(owners_, bound->owner, &OwnerBinding::id);
            if (owner != owners_.end())
                return {Code::ok, 0, true, {*owner}};
        }
        return {Code::ok, 0, false, owners_};
    }

  public:
    Directory() = default;
    Directory(Directory const&) = delete;
    Directory& operator=(Directory const&) = delete;
    [[nodiscard]] Code register_owner(OwnerBinding value) {
        if (!on_owner())
            return Code::foreign_owner;
        if (!valid(value.id) || !value.token)
            return Code::invalid;
        auto at = std::ranges::find(owners_, value.id, &OwnerBinding::id);
        if (at == owners_.end())
            owners_.push_back(std::move(value));
        else
            at->token = value.token;
        return Code::ok;
    }
    [[nodiscard]] Code bind(ModuleBinding value) {
        if (!on_owner())
            return Code::foreign_owner;
        if (!valid(value.module) || !valid(value.owner))
            return Code::invalid;
        auto at = std::ranges::find(bindings_, value.module, &ModuleBinding::module);
        if (at == bindings_.end())
            bindings_.push_back(std::move(value));
        else
            at->owner = std::move(value.owner);
        return Code::ok;
    }
    [[nodiscard]] Route resolve(std::string name) const {
        if (!on_owner())
            return {Code::foreign_owner};
        if (name.find('\0') != name.npos)
            return {Code::invalid};
        return route_value(text::strip(std::move(name)));
    }
    [[nodiscard]] Route begin(Request request) {
        if (!on_owner())
            return {Code::foreign_owner};
        if (static_cast<unsigned>(request.action) > static_cast<unsigned>(Action::reattach) ||
            request.module.find('\0') != request.module.npos ||
            request.normalized.find('\0') != request.normalized.npos ||
            text::strip(request.module) != request.normalized)
            return {Code::invalid};
        if (std::ranges::any_of(active_, [&](auto const& row) {
                return row.second.request.normalized == request.normalized;
            }))
            return {Code::busy};
        if (next_ == std::numeric_limits<Number>::max())
            return {Code::exhausted};
        auto route = route_value(request.normalized);
        route.ticket = next_++;
        active_.try_emplace(route.ticket, Operation{std::move(request), route});
        return route;
    }
    [[nodiscard]] Call select(Resolution value) {
        if (!on_owner())
            return {Code::foreign_owner};
        auto at = active_.find(value.ticket);
        if (at == active_.end() || at->second.phase != S::Resolving)
            return {Code::stale};
        auto& operation = at->second;
        auto const& route = operation.route;
        OwnerBinding selected;
        if (route.direct) {
            if (!value.rows.empty() || route.candidates.size() != 1)
                return {Code::invalid};
            selected = route.candidates.front();
        } else {
            if (value.rows.size() > route.candidates.size())
                return {Code::invalid};
            for (std::size_t i = 0; i < value.rows.size(); ++i) {
                auto const& candidate = route.candidates[i];
                auto const& match = value.rows[i];
                if (match.owner != candidate.token || selected.token)
                    return {Code::invalid};
                if (match.matched)
                    selected = candidate;
            }
            if (!selected.token && value.rows.size() != route.candidates.size())
                return {Code::invalid};
        }
        auto target = lifecycle_target(operation.phase, selected.token ? E::Select : E::NoOwner);
        if (!target)
            return {Code::invalid};
        if (!selected.token) {
            active_.erase(at);
            return {};
        }
        operation.phase = *target;
        operation.selected = selected;
        return {Code::ok, value.ticket, selected.token, std::move(selected.id)};
    }
    [[nodiscard]] Code settle(Receipt value) {
        if (!on_owner())
            return Code::foreign_owner;
        auto at = active_.find(value.ticket);
        if (at == active_.end() || at->second.phase != S::Calling)
            return Code::stale;
        auto const& operation = at->second;
        if (operation.selected.token != value.owner || operation.selected.id != value.owner_id ||
            operation.request.module != value.module)
            return Code::invalid;
        if (lifecycle_target(operation.phase, E::Settle) != S::Done)
            return Code::invalid;
        if (value.status == "ok") {
            if (operation.request.action == Action::detach)
                detached_.insert(operation.request.module);
            else
                detached_.erase(operation.request.module);
        }
        active_.erase(at);
        return Code::ok;
    }
    [[nodiscard]] Code abandon(Ticket value) {
        if (!on_owner())
            return Code::foreign_owner;
        auto at = active_.find(value.value);
        if (at == active_.end())
            return Code::stale;
        if (lifecycle_target(at->second.phase, E::Abandon) != S::Done)
            return Code::invalid;
        active_.erase(at);
        return Code::ok;
    }
    [[nodiscard]] View read() const {
        if (!on_owner())
            return {Code::foreign_owner};
        View result{Code::ok, owners_, bindings_};
        result.detached.assign(detached_.begin(), detached_.end());
        std::set<Number> retained;
        for (auto const& row : owners_)
            retained.insert(row.token);
        for (auto const& [ticket, operation] : active_)
            for (auto const& row : operation.route.candidates)
                retained.insert(row.token);
        result.retained.assign(retained.begin(), retained.end());
        return result;
    }
};
using ResidentDirectory = Directory<true>;
using SerializedDirectory = Directory<false>;
}
