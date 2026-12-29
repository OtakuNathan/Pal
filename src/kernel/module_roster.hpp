#pragma once
#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <set>
#include <optional>
#include <string>
#include "../include/pal_native/thread_affinity.hpp"
#include "../include/pal_native/transfer.hpp"
#include <utility>
#include <vector>
#define SM_DEF "module_name_relation.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "module_background_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::kernel {
using ModuleNameRelation = jacquard::ModuleNameRelation;
enum class ModuleCode { ok, duplicate, invalid, exhausted, foreign_owner, busy };
struct ModuleEntry {
    std::string id;
    std::uint64_t ticket = 0, payload = 0;
};
struct ModuleClaim {
    std::string id;
    std::uint64_t payload = 0;
};
struct ModuleRelease {
    std::string id;
    std::uint64_t ticket = 0;
};
struct ModuleReceipt {
    ModuleCode code = ModuleCode::ok;
    std::uint64_t ticket = 0, payload = 0;
};
struct ModuleView {
    ModuleCode code = ModuleCode::ok;
    std::vector<ModuleEntry> rows{};
};
using ModuleBackgroundPhase = jacquard::ModuleBackgroundPhase;
enum class ModuleWorkAction { acquire, close, retire, resume, inspect };
struct ModuleWorkCommand {
    std::uint64_t ticket = 0;
    ModuleWorkAction action = ModuleWorkAction::inspect;
    std::uint64_t token = 0;
};
struct ModuleWorkReceipt {
    ModuleCode code = ModuleCode::ok;
    std::uint64_t token = 0, active = 0;
    bool retired = true;
};
inline std::optional<ModuleBackgroundPhase::State>
module_work_target(ModuleBackgroundPhase::State state,
                   ModuleBackgroundPhase::Event event) noexcept {
    auto edges = ModuleBackgroundPhase::edges();
    for (std::size_t i = 0; i < ModuleBackgroundPhase::kNumEdges; ++i)
        if (edges[i].from == state && edges[i].event == event)
            return edges[i].to;
    return {};
}
inline std::optional<ModuleNameRelation::State>
module_name_target(ModuleNameRelation::State relation, ModuleNameRelation::Event event) noexcept {
    auto edges = ModuleNameRelation::edges();
    for (std::size_t i = 0; i < ModuleNameRelation::kNumEdges; ++i)
        if (edges[i].from == relation && edges[i].event == event)
            return edges[i].to;
    return {};
}

// A small resident roster owns ordered membership and exact generation
// identity. Payload tokens identify detached language adapter bindings, never
// executable callbacks or external permissions.
template <bool resident_affine> class ModuleRoster final {
    using S = ModuleNameRelation::State;
    using E = ModuleNameRelation::Event;
    const ThreadAffinity owner_{};
    using WorkState = ModuleBackgroundPhase::State;
    using WorkEvent = ModuleBackgroundPhase::Event;
    struct WorkOwner {
        WorkState state = WorkState::Open;
        std::set<std::uint64_t> active;
    };
    std::uint64_t next_ = 1, next_work_ = 1;
    std::vector<ModuleEntry> rows_;
    std::map<std::uint64_t, WorkOwner> work_;

    [[nodiscard]] bool on_owner() const noexcept {
        if constexpr (resident_affine)
            return owner_.here();
        return true;
    }

  public:
    ModuleRoster() = default;
    ModuleRoster(ModuleRoster const&) = delete;
    ModuleRoster& operator=(ModuleRoster const&) = delete;
    [[nodiscard]] ModuleReceipt claim(ModuleClaim value) {
        if (!on_owner())
            return {ModuleCode::foreign_owner};
        if (value.id.empty() || value.id.find('\0') != value.id.npos || !value.payload)
            return {ModuleCode::invalid};
        auto at = std::ranges::find(rows_, value.id, &ModuleEntry::id);
        auto relation = at == rows_.end() ? S::Vacant : S::Other;
        if (module_name_target(relation, E::Claim) != S::Self)
            return at == rows_.end()
                       ? ModuleReceipt{ModuleCode::invalid}
                       : ModuleReceipt{ModuleCode::duplicate, at->ticket, at->payload};
        if (std::ranges::find(rows_, value.payload, &ModuleEntry::payload) != rows_.end())
            return {ModuleCode::invalid};
        if (next_ == std::numeric_limits<std::uint64_t>::max())
            return {ModuleCode::exhausted};
        auto ticket = next_++;
        work_.try_emplace(ticket);
        auto payload = value.payload;
        rows_.push_back({transfer::move(value).id, ticket, payload});
        return {ModuleCode::ok, ticket, payload};
    }
    [[nodiscard]] ModuleReceipt release(ModuleRelease value) {
        if (!on_owner())
            return {ModuleCode::foreign_owner};
        auto at = std::ranges::find(rows_, value.id, &ModuleEntry::id);
        auto relation = at == rows_.end()            ? S::Vacant
                        : at->ticket == value.ticket ? S::Self
                                                     : S::Other;
        auto target = module_name_target(relation, E::Release);
        if (!target)
            return {ModuleCode::invalid};
        if (relation != S::Self || *target != S::Vacant)
            return {};
        auto background = work_.find(at->ticket);
        if (background == work_.end())
            return {ModuleCode::invalid};
        if (!background->second.active.empty())
            return {ModuleCode::busy, at->ticket, at->payload};
        auto result = ModuleReceipt{ModuleCode::ok, at->ticket, at->payload};
        work_.erase(background);
        rows_.erase(at);
        return result;
    }
    [[nodiscard]] ModuleWorkReceipt background(ModuleWorkCommand command) {
        if (!on_owner())
            return {ModuleCode::foreign_owner};
        if (!command.ticket || static_cast<unsigned>(command.action) >
                                   static_cast<unsigned>(ModuleWorkAction::inspect))
            return {ModuleCode::invalid};
        if ((command.action == ModuleWorkAction::close) != (command.token != 0))
            return {ModuleCode::invalid};
        auto found = work_.find(command.ticket);
        // A fully removed generation has no authority to acquire or resume
        // work, and an old close cannot touch its replacement.
        if (found == work_.end())
            return {};
        auto* owner = &found->second;
        auto receipt = [owner](ModuleCode code, std::uint64_t token) {
            return ModuleWorkReceipt{code, token, owner->active.size(),
                                     owner->state == WorkState::Retired};
        };
        constexpr WorkEvent events[]{WorkEvent::Acquire, WorkEvent::Close, WorkEvent::Retire,
                                     WorkEvent::Resume, WorkEvent::Inspect};
        auto target =
            module_work_target(owner->state, events[static_cast<unsigned>(command.action)]);
        if (!target)
            return command.action == ModuleWorkAction::acquire ? receipt(ModuleCode::ok, 0)
                                                               : receipt(ModuleCode::invalid, 0);
        if (command.action == ModuleWorkAction::retire && !owner->active.empty())
            return receipt(ModuleCode::busy, 0);
        std::uint64_t token = 0;
        if (command.action == ModuleWorkAction::acquire) {
            if (next_work_ == std::numeric_limits<std::uint64_t>::max())
                return receipt(ModuleCode::exhausted, 0);
            token = next_work_++;
            owner->active.insert(token);
        } else if (command.action == ModuleWorkAction::close)
            owner->active.erase(command.token);
        owner->state = *target;
        return receipt(ModuleCode::ok, token);
    }
    [[nodiscard]] ModuleReceipt lookup(std::string id) const {
        if (!on_owner())
            return {ModuleCode::foreign_owner};
        auto at = std::ranges::find(rows_, id, &ModuleEntry::id);
        return at == rows_.end() ? ModuleReceipt{}
                                 : ModuleReceipt{ModuleCode::ok, at->ticket, at->payload};
    }
    [[nodiscard]] ModuleView read() const {
        if (!on_owner())
            return {ModuleCode::foreign_owner};
        return {ModuleCode::ok, rows_};
    }
};

using ResidentModuleRoster = ModuleRoster<true>;
using SerializedModuleRoster = ModuleRoster<false>;
}
