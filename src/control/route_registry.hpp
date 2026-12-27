#pragma once
#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/transfer.hpp"
#include "../execution/registry_authority.hpp"
#include "route_status.hpp"
#include <algorithm>
#include <map>
#include <optional>
#include <type_traits>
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
    struct Publication {
        execution::RegistryAuthority authority;
        std::map<std::uint64_t, Mounted> mounted;
        std::map<Key, RoutePin> routes;
    };
    static_assert(std::is_nothrow_move_constructible_v<Publication>);
    std::optional<Publication> current_{Publication{}};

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
    std::vector<execution::MountNumber> retained(std::set<std::uint64_t> const* except) const {
        std::vector<execution::MountNumber> result;
        result.reserve(current_->mounted.size() + 1);
        for (auto row = current_->mounted.begin(); row != current_->mounted.end(); ++row)
            if (!except->contains(row->first))
                result.push_back({row->first});
        return result;
    }

  public:
    // Owner-lane methods are bounded synchronous publication transactions. The
    // language facade retains callback payloads by mount/slot, not by name.
    // All contributions are verified and staged before one generation CAS.
    // The returned mount order is exactly the caller's contribution order.
    [[nodiscard]] BatchPublished install_batch(std::vector<Contribution> contributions) {
        return replace_batch({}, transfer::move(contributions));
    }
    // Validate conflicts against retained mounts. A failed replacement never
    // withdraws a working generation, including its aliases.
    [[nodiscard]] BatchPublished replace_batch(std::vector<MountNumber> retired_mounts,
                                               std::vector<Contribution> contributions) {
        auto current = current_->authority.snapshot().generation;
        std::set<std::uint64_t> retired;
        for (auto mount : retired_mounts) {
            if (!current_->mounted.contains(mount.value))
                return {Code::withdrawn, current};
            if (!retired.insert(mount.value).second)
                return {Code::invalid, current};
        }
        if (contributions.empty() || current == std::numeric_limits<std::uint64_t>::max())
            return {Code::invalid, current};
        std::set<Key> unique;
        for (auto contribution = contributions.cbegin(); contribution != contributions.cend();
             ++contribution) {
            if (contribution->owner.empty() || contribution->routes.empty())
                return {Code::invalid, current};
            for (auto row = contribution->routes.begin(); row != contribution->routes.end();
                 ++row) {
                if (!row->slot || !valid_key(row->kind, row->key))
                    return {Code::invalid, current};
                Key key{row->kind, row->key};
                auto live = current_->routes.find(key);
                if ((live != current_->routes.end() && !retired.contains(live->second.mount)) ||
                    !unique.insert(transfer::move(key)).second)
                    return {Code::conflict, current};
            }
        }
        auto children = retained(&retired);
        // Prepare the entire detached mount relation and route payload before
        // publication. A refused later contribution cannot expose an earlier one.
        auto candidate = *current_;
        for (auto mount : retired) {
            auto it = candidate.mounted.find(mount);
            for (auto key = it->second.keys.begin(); key != it->second.keys.end(); ++key)
                candidate.routes.erase(*key);
            candidate.mounted.erase(it);
        }
        std::vector<MountNumber> installed;
        installed.reserve(contributions.size());
        for (auto contribution : transfer::Drain{transfer::move(contributions)}) {
            auto prepared = candidate.authority.prepare();
            if (prepared.code != Code::ok)
                return {prepared.code, current};
            auto id = prepared.mount.value;
            children.push_back(prepared.mount);
            installed.push_back({id});
            Mounted entry{std::exchange(contribution.owner, {}), {}};
            entry.keys.reserve(contribution.routes.size());
            for (auto row : transfer::Drain{transfer::move(contribution).routes}) {
                const auto slot = row.slot;
                Key key{row.kind, transfer::move(row).key};
                entry.keys.push_back(key);
                candidate.routes.emplace(transfer::move(key), RoutePin{Code::ok, id, slot});
            }
            candidate.mounted.emplace(id, transfer::move(entry));
        }
        auto published =
            candidate.authority.publish({current, current + 1, transfer::move(children)});
        if (published.code != Code::ok)
            return {published.code, published.generation};
        current_.emplace(transfer::move(candidate));
        return {Code::ok, published.generation, transfer::move(installed)};
    }
    [[nodiscard]] Published install(Contribution contribution) {
        std::vector<Contribution> values;
        values.push_back(transfer::move(contribution));
        auto result = install_batch(transfer::move(values));
        return {result.code, result.generation,
                result.mounts.empty() ? 0 : result.mounts.front().value};
    }

    [[nodiscard]] BatchPublished withdraw_batch(std::vector<MountNumber> mounts) {
        auto current = current_->authority.snapshot().generation;
        if (mounts.empty())
            return {Code::invalid, current};
        std::set<std::uint64_t> retired;
        for (auto mount : mounts) {
            if (!current_->mounted.contains(mount.value))
                return {Code::withdrawn, current};
            if (!retired.insert(mount.value).second)
                return {Code::invalid, current};
        }
        if (current == std::numeric_limits<std::uint64_t>::max())
            return {Code::unavailable, current};
        auto receipt = current_->authority.publish({current, current + 1, retained(&retired)});
        if (receipt.code != Code::ok)
            return {receipt.code, receipt.generation};
        // All keys belong to exact admitted mount identities; no owner-name
        // lookup may accidentally withdraw a successor or unrelated domain.
        for (auto mount : mounts) {
            auto entry = current_->mounted.find(mount.value);
            for (auto key = entry->second.keys.begin(); key != entry->second.keys.end(); ++key)
                current_->routes.erase(*key);
            current_->mounted.erase(entry);
        }
        return {Code::ok, receipt.generation, transfer::move(mounts)};
    }
    [[nodiscard]] Published withdraw(std::uint64_t mount) {
        auto result = withdraw_batch({{mount}});
        return {result.code, result.generation,
                result.mounts.empty() ? 0 : result.mounts.front().value};
    }

    [[nodiscard]] RoutePin resolve(RouteQuery query) const {
        auto it = current_->routes.find(Key{query.kind, transfer::move(query).key});
        if (it == current_->routes.end())
            return {};
        auto pin = it->second;
        if (auto code = current_->authority.admit({pin.mount}); code != Code::ok)
            return {code};
        return pin;
    }
    [[nodiscard]] bool matches(ExactRoute exact) const {
        auto pin = resolve(std::exchange(exact.route, {}));
        return pin.code == Code::ok && pin.mount == exact.mount && pin.slot == exact.slot;
    }

    [[nodiscard]] CommandCatalogue command_catalogue() const {
        auto generation = current_->authority.snapshot().generation;
        CommandCatalogue snapshot{Code::ok, generation, {}};
        for (auto row = current_->mounted.begin(); row != current_->mounted.end(); ++row) {
            const auto mount = row->first;
            if (auto code = current_->authority.admit({mount}); code != Code::ok)
                return {code, generation, {}};
            std::map<std::uint64_t, std::size_t> commands;
            auto const* keys = &row->second.keys;
            for (auto key = keys->begin(); key != keys->end(); ++key) {
                if (key->first != RouteKind::command)
                    continue;
                auto found = current_->routes.find(*key);
                if (found == current_->routes.end() || found->second.code != Code::ok ||
                    found->second.mount != mount || !found->second.slot)
                    return {Code::invalid, generation, {}};
                auto slot = found->second.slot;
                auto [it, inserted] = commands.try_emplace(slot, snapshot.rows.size());
                if (inserted)
                    snapshot.rows.push_back({key->second, {}, mount, slot});
                else
                    snapshot.rows[it->second].aliases.push_back(key->second);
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
        for (auto row : transfer::Drain{transfer::move(catalogue).rows}) {
            result.alias_count += row.aliases.size();
            result.commands.push_back(transfer::move(row).name);
        }
        std::sort(result.commands.begin(), result.commands.end());
        return result;
    }
};
}
