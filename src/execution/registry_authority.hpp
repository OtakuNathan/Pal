#pragma once
#include "../include/pal_native/transfer.hpp"
#include "gate_contract.hpp"
#include <optional>
#include <type_traits>
#include <map>
#include <set>
#include <vector>
#include <limits>
#define SM_DEF "mount_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::execution {
struct MountNumber {
    std::uint64_t value = 0;
};
struct MountReceipt {
    GateCode code;
    MountNumber mount;
};
struct RegistryUpdate {
    std::uint64_t expected, candidate;
    std::vector<MountNumber> mounts;
};
struct RegistryReceipt {
    GateCode code;
    std::uint64_t generation = 0;
};
struct MountMachine final : jacquard::ExecutionMountPhase::Machine<MountMachine> {
    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(MountMachine::validate_rulebook());

// Only the FF owner accesses this relation. Python retains immutable payloads,
// but the generation CAS and every liveness transition belong to this owner.
class RegistryAuthority final {
    using State = MountMachine::State;
    using Event = MountMachine::Event;
    struct Publication {
        std::map<std::uint64_t, MountMachine> tokens;
        std::set<std::uint64_t> mounted;
        std::uint64_t generation = 0;
    };
    static_assert(std::is_nothrow_move_constructible_v<Publication>);
    // The lane already owns this authority's write lease. Replace its relation
    // in place as one generation, without borrowing the member containers.
    std::optional<Publication> current_{Publication{}};
    std::uint64_t next_ = 1;

    [[nodiscard]] bool known(MountNumber mount) const noexcept {
        return mount.value != 0 && (next_ == 0 || mount.value < next_);
    }

  public:
    [[nodiscard]] MountReceipt prepare() {
        if (!next_)
            return {GateCode::unavailable, {}};
        auto id = next_++;
        current_->tokens.try_emplace(id);
        return {GateCode::ok, {id}};
    }
    [[nodiscard]] RegistryReceipt snapshot() const noexcept {
        return {GateCode::ok, current_->generation};
    }
    [[nodiscard]] GateCode admit(MountNumber mount) const noexcept {
        if (!known(mount))
            return GateCode::wrong_mount;
        auto found = current_->tokens.find(mount.value);
        if (found == current_->tokens.end())
            return GateCode::withdrawn;
        auto state = found->second.state();
        return state == State::Published || state == State::Private ? GateCode::ok
                                                                    : GateCode::withdrawn;
    }
    [[nodiscard]] GateCode activate_private(MountNumber mount) noexcept {
        auto found = current_->tokens.find(mount.value);
        if (!known(mount) || found == current_->tokens.end())
            return GateCode::wrong_mount;
        return found->second.dispatch<Event::ActivatePrivate>() ? GateCode::ok
                                                                : GateCode::wrong_phase;
    }
    [[nodiscard]] GateCode revoke(MountNumber mount) noexcept {
        if (!known(mount))
            return GateCode::wrong_mount;
        auto found = current_->tokens.find(mount.value);
        if (found == current_->tokens.end())
            return GateCode::ok;
        if (found->second.state() != State::Revoked && !found->second.dispatch<Event::Revoke>())
            return GateCode::wrong_phase;
        // Retain a revoked member until the next publication removes its metadata.
        // All other retired identities are tombstoned by the monotonically issued
        // number, not a growing table of historical mounts.
        if (!current_->mounted.contains(mount.value))
            current_->tokens.erase(found);
        return GateCode::ok;
    }
    [[nodiscard]] RegistryReceipt publish(RegistryUpdate update) {
        if (update.expected != current_->generation)
            return {GateCode::conflict, current_->generation};
        if (current_->generation == std::numeric_limits<std::uint64_t>::max() ||
            update.candidate != current_->generation + 1)
            return {GateCode::invalid, current_->generation};
        std::set<std::uint64_t> candidate;
        for (auto mount : update.mounts) {
            auto found = current_->tokens.find(mount.value);
            if (!known(mount) || found == current_->tokens.end())
                return {GateCode::wrong_mount, current_->generation};
            if (!candidate.insert(mount.value).second)
                return {GateCode::invalid, current_->generation};
            if (!current_->mounted.contains(mount.value) &&
                found->second.state() != State::Prepared)
                return {GateCode::wrong_phase, current_->generation};
        }
        // Prepare a replacement relation. A rejected transition cannot revoke
        // existing mounts or expose part of an invalid candidate.
        auto tokens = current_->tokens;
        for (auto id : current_->mounted) {
            if (candidate.contains(id))
                continue;
            auto found = tokens.find(id);
            if (found == tokens.end())
                return {GateCode::wrong_phase, current_->generation};
            if (found->second.state() != State::Revoked && !found->second.dispatch<Event::Revoke>())
                return {GateCode::wrong_phase, current_->generation};
            tokens.erase(found);
        }
        for (auto id : candidate) {
            if (current_->mounted.contains(id))
                continue;
            auto found = tokens.find(id);
            if (found == tokens.end() || !found->second.dispatch<Event::Publish>())
                return {GateCode::wrong_phase, current_->generation};
        }
        current_.emplace(
            Publication{transfer::move(tokens), transfer::move(candidate), update.candidate});
        return {GateCode::ok, current_->generation};
    }
};
}
