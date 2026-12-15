#pragma once
#include "../execution/registry_authority.hpp"
#include "route_status.hpp"
#include <algorithm>
#include <map>
#include <limits>
#include <set>
#include <string_view>
#include <string>
#include <tuple>
#include <vector>

namespace pal::native_v1::control {
// This is a distinct namespace, never an Execution/model route. The only
// shared mechanism is the generated (Jacquard) mount/publication authority.
enum class RouteKind : unsigned { command, interaction, action };
struct RouteDeclaration {
    RouteKind kind;
    std::string key;
    std::uint64_t slot;
};
struct Contribution {
    std::string owner;
    std::vector<RouteDeclaration> routes;
};
struct Published {
    execution::GateCode code = execution::GateCode::invalid;
    std::uint64_t generation = 0, mount = 0;
};
struct RouteQuery {
    RouteKind kind;
    std::string key;
};
struct MountNumber {
    std::uint64_t value;
};
struct BatchPublished {
    execution::GateCode code = execution::GateCode::invalid;
    std::uint64_t generation = 0;
    std::vector<MountNumber> mounts{};
};
struct RoutePin {
    execution::GateCode code = execution::GateCode::withdrawn;
    std::uint64_t mount = 0, slot = 0;
};
struct ExactRoute {
    RouteQuery route;
    std::uint64_t mount, slot;
};
// Detached display-only view. Within one mount, the first command key
// declared for a slot is canonical and its subsequent keys are aliases.
struct CommandRoute {
    std::string name;
    std::vector<std::string> aliases;
    std::uint64_t mount, slot;
};
struct CommandCatalogue {
    execution::GateCode code = execution::GateCode::invalid;
    std::uint64_t generation = 0;
    std::vector<CommandRoute> rows;
};

class RouteRegistry final {
    using Code = execution::GateCode;
    using Key = std::pair<RouteKind, std::string>;
    struct Mounted {
        std::string owner;
        std::vector<Key> keys;
    };
    execution::RegistryAuthority authority_;
    std::map<std::uint64_t, Mounted> mounted_;
    std::map<Key, RoutePin> routes_;

    static bool valid_key(RouteKind kind, std::string_view key) noexcept {
        if (key.empty() || key.find('\0') != key.npos)
            return false;
        if (kind == RouteKind::command) {
            if (key.size() > 32)
                return false;
            for (auto c : key)
                if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'))
                    return false;
            return true;
        }
        if (kind == RouteKind::interaction)
            return key != "control.command.run" && key != "control.action.dispatch";
        return kind == RouteKind::action;
    }
    std::vector<execution::MountNumber> retained(std::set<std::uint64_t> const& except = {}) const {
        std::vector<execution::MountNumber> result;
        result.reserve(mounted_.size() + 1);
        for (auto const& [mount, _] : mounted_)
            if (!except.contains(mount))
                result.push_back({mount});
        return result;
    }

  public:
    // Owner-lane methods are bounded synchronous publication transactions. The
    // language facade retains callback payloads by mount/slot, not by name.
    // All contributions are verified and staged before one generation CAS.
    // The returned mount order is exactly the caller's contribution order.
    [[nodiscard]] BatchPublished install_batch(std::vector<Contribution> contributions) {
        return replace_batch({}, std::move(contributions));
    }
    // Validate conflicts against retained mounts. A failed replacement never
    // withdraws a working generation, including its aliases.
    [[nodiscard]] BatchPublished replace_batch(std::vector<MountNumber> retired_mounts,
                                               std::vector<Contribution> contributions) {
        auto current = authority_.snapshot().generation;
        std::set<std::uint64_t> retired;
        for (auto mount : retired_mounts) {
            if (!mounted_.contains(mount.value))
                return {Code::withdrawn, current};
            if (!retired.insert(mount.value).second)
                return {Code::invalid, current};
        }
        if (contributions.empty() || current == std::numeric_limits<std::uint64_t>::max())
            return {Code::invalid, current};
        std::set<Key> unique;
        for (auto const& contribution : contributions) {
            if (contribution.owner.empty() || contribution.routes.empty())
                return {Code::invalid, current};
            for (auto const& row : contribution.routes) {
                if (!row.slot || !valid_key(row.kind, row.key))
                    return {Code::invalid, current};
                Key key{row.kind, row.key};
                auto live = routes_.find(key);
                if ((live != routes_.end() && !retired.contains(live->second.mount)) ||
                    !unique.insert(std::move(key)).second)
                    return {Code::conflict, current};
            }
        }
        auto children = retained(retired);
        // Prepare the entire detached mount relation and route payload before
        // publication. A refused later contribution cannot expose an earlier one.
        auto candidate_authority = authority_;
        auto candidate = routes_;
        auto candidate_mounts = mounted_;
        for (auto mount : retired) {
            auto it = candidate_mounts.find(mount);
            for (auto const& key : it->second.keys)
                candidate.erase(key);
            candidate_mounts.erase(it);
        }
        std::vector<MountNumber> installed;
        installed.reserve(contributions.size());
        for (auto& contribution : contributions) {
            auto prepared = candidate_authority.prepare();
            if (prepared.code != Code::ok)
                return {prepared.code, current};
            auto id = prepared.mount.value;
            children.push_back(prepared.mount);
            installed.push_back({id});
            Mounted entry{std::move(contribution.owner), {}};
            entry.keys.reserve(contribution.routes.size());
            for (auto& row : contribution.routes) {
                Key key{row.kind, std::move(row.key)};
                entry.keys.push_back(key);
                candidate.emplace(std::move(key), RoutePin{Code::ok, id, row.slot});
            }
            candidate_mounts.emplace(id, std::move(entry));
        }
        auto published = candidate_authority.publish({current, current + 1, std::move(children)});
        if (published.code != Code::ok)
            return {published.code, published.generation};
        authority_ = std::move(candidate_authority);
        routes_.swap(candidate);
        mounted_.swap(candidate_mounts);
        return {Code::ok, published.generation, std::move(installed)};
    }
    [[nodiscard]] Published install(Contribution contribution) {
        std::vector<Contribution> values;
        values.push_back(std::move(contribution));
        auto result = install_batch(std::move(values));
        return {result.code, result.generation,
                result.mounts.empty() ? 0 : result.mounts.front().value};
    }

    [[nodiscard]] BatchPublished withdraw_batch(std::vector<MountNumber> mounts) {
        auto current = authority_.snapshot().generation;
        if (mounts.empty())
            return {Code::invalid, current};
        std::set<std::uint64_t> retired;
        for (auto mount : mounts) {
            if (!mounted_.contains(mount.value))
                return {Code::withdrawn, current};
            if (!retired.insert(mount.value).second)
                return {Code::invalid, current};
        }
        if (current == std::numeric_limits<std::uint64_t>::max())
            return {Code::unavailable, current};
        auto receipt = authority_.publish({current, current + 1, retained(retired)});
        if (receipt.code != Code::ok)
            return {receipt.code, receipt.generation};
        // All keys belong to exact admitted mount identities; no owner-name
        // lookup may accidentally withdraw a successor or unrelated domain.
        for (auto mount : mounts) {
            auto entry = mounted_.find(mount.value);
            for (auto const& key : entry->second.keys)
                routes_.erase(key);
            mounted_.erase(entry);
        }
        return {Code::ok, receipt.generation, std::move(mounts)};
    }
    [[nodiscard]] Published withdraw(std::uint64_t mount) {
        auto result = withdraw_batch({{mount}});
        return {result.code, result.generation,
                result.mounts.empty() ? 0 : result.mounts.front().value};
    }

    [[nodiscard]] RoutePin resolve(RouteQuery query) const {
        auto it = routes_.find(Key{query.kind, std::move(query.key)});
        if (it == routes_.end())
            return {};
        auto pin = it->second;
        if (auto code = authority_.admit({pin.mount}); code != Code::ok)
            return {code};
        return pin;
    }
    [[nodiscard]] bool matches(ExactRoute exact) const {
        auto pin = resolve(std::move(exact.route));
        return pin.code == Code::ok && pin.mount == exact.mount && pin.slot == exact.slot;
    }

    [[nodiscard]] CommandCatalogue command_catalogue() const {
        auto generation = authority_.snapshot().generation;
        CommandCatalogue snapshot{Code::ok, generation, {}};
        for (auto const& [mount, mounted] : mounted_) {
            if (auto code = authority_.admit({mount}); code != Code::ok)
                return {code, generation, {}};
            std::map<std::uint64_t, std::size_t> commands;
            for (auto const& key : mounted.keys) {
                if (key.first != RouteKind::command)
                    continue;
                auto found = routes_.find(key);
                if (found == routes_.end() || found->second.code != Code::ok ||
                    found->second.mount != mount || !found->second.slot)
                    return {Code::invalid, generation, {}};
                auto slot = found->second.slot;
                auto [it, inserted] = commands.try_emplace(slot, snapshot.rows.size());
                if (inserted)
                    snapshot.rows.push_back({key.second, {}, mount, slot});
                else
                    snapshot.rows[it->second].aliases.push_back(key.second);
            }
        }
        return snapshot;
    }
    [[nodiscard]] RegistryStatus status() const {
        auto catalogue = command_catalogue();
        RegistryStatus result{catalogue.code, catalogue.generation, 0, {}};
        if (catalogue.code != Code::ok)
            return result;
        result.commands.reserve(catalogue.rows.size());
        for (auto& row : catalogue.rows) {
            result.alias_count += row.aliases.size();
            result.commands.push_back(std::move(row.name));
        }
        std::sort(result.commands.begin(), result.commands.end());
        return result;
    }
};
}
