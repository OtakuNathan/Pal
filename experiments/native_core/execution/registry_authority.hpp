#pragma once
#include "gate_contract.hpp"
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
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, MountMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(MountMachine::validate_rulebook());

// Only the FF owner accesses this relation. Python retains immutable payloads,
// but the generation CAS and every liveness transition belong to this owner.
class RegistryAuthority final {
    using State = MountMachine::State;
    using Event = MountMachine::Event;
    std::map<std::uint64_t, MountMachine> tokens_;
    std::set<std::uint64_t> mounted_;
    std::uint64_t generation_ = 0, next_ = 1;

    [[nodiscard]] bool known(MountNumber mount) const noexcept {
        return mount.value != 0 && (next_ == 0 || mount.value < next_);
    }

  public:
    [[nodiscard]] MountReceipt prepare() {
        if (!next_)
            return {GateCode::unavailable, {}};
        auto id = next_++;
        tokens_.try_emplace(id);
        return {GateCode::ok, {id}};
    }
    [[nodiscard]] RegistryReceipt snapshot() const noexcept {
        return {GateCode::ok, generation_};
    }
    [[nodiscard]] GateCode admit(MountNumber mount) const noexcept {
        if (!known(mount))
            return GateCode::wrong_mount;
        auto found = tokens_.find(mount.value);
        if (found == tokens_.end())
            return GateCode::withdrawn;
        auto state = found->second.state();
        return state == State::Published || state == State::Private ? GateCode::ok
                                                                    : GateCode::withdrawn;
    }
    [[nodiscard]] GateCode activate_private(MountNumber mount) noexcept {
        auto found = tokens_.find(mount.value);
        if (!known(mount) || found == tokens_.end())
            return GateCode::wrong_mount;
        return found->second.dispatch<Event::ActivatePrivate>() ? GateCode::ok
                                                                : GateCode::wrong_phase;
    }
    [[nodiscard]] GateCode revoke(MountNumber mount) noexcept {
        if (!known(mount))
            return GateCode::wrong_mount;
        auto found = tokens_.find(mount.value);
        if (found == tokens_.end())
            return GateCode::ok;
        if (found->second.state() != State::Revoked && !found->second.dispatch<Event::Revoke>())
            return GateCode::wrong_phase;
        // Retain a revoked member until the next publication removes its metadata.
        // All other retired identities are tombstoned by the monotonically issued
        // number, not a growing table of historical mounts.
        if (!mounted_.contains(mount.value))
            tokens_.erase(found);
        return GateCode::ok;
    }
    [[nodiscard]] RegistryReceipt publish(RegistryUpdate const& update) {
        if (update.expected != generation_)
            return {GateCode::conflict, generation_};
        if (generation_ == std::numeric_limits<std::uint64_t>::max() ||
            update.candidate != generation_ + 1)
            return {GateCode::invalid, generation_};
        std::set<std::uint64_t> candidate;
        for (auto mount : update.mounts) {
            auto found = tokens_.find(mount.value);
            if (!known(mount) || found == tokens_.end())
                return {GateCode::wrong_mount, generation_};
            if (!candidate.insert(mount.value).second)
                return {GateCode::invalid, generation_};
            if (!mounted_.contains(mount.value) && found->second.state() != State::Prepared)
                return {GateCode::wrong_phase, generation_};
        }
        // Prepare a replacement relation. A rejected transition cannot revoke
        // existing mounts or expose part of an invalid candidate.
        auto tokens = tokens_;
        for (auto id : mounted_) {
            if (candidate.contains(id))
                continue;
            auto found = tokens.find(id);
            if (found == tokens.end())
                return {GateCode::wrong_phase, generation_};
            if (found->second.state() != State::Revoked && !found->second.dispatch<Event::Revoke>())
                return {GateCode::wrong_phase, generation_};
            tokens.erase(found);
        }
        for (auto id : candidate) {
            if (mounted_.contains(id))
                continue;
            auto found = tokens.find(id);
            if (found == tokens.end() || !found->second.dispatch<Event::Publish>())
                return {GateCode::wrong_phase, generation_};
        }
        tokens_.swap(tokens);
        mounted_.swap(candidate);
        generation_ = update.candidate;
        return {GateCode::ok, generation_};
    }
};
}
