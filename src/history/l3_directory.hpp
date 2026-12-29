#pragma once
#include "../include/pal_native/transfer.hpp"
#include "../kernel/module_roster.hpp"
#include "l3_provider_id.hpp"
#include <string>
#include <string_view>
#include <pal_native/thread_affinity.hpp>
#include <utility>
#define SM_DEF "l3_binding_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::memory {
using kernel::ModuleClaim;
using kernel::ModuleCode;
using kernel::ModuleReceipt;
using kernel::ModuleRelease;
using kernel::ModuleView;
struct ProviderSelection {
    std::string id;
    bool if_default = false;
};
struct ProviderSelectionReceipt {
    ModuleCode code = ModuleCode::ok;
    std::string id;
};

struct CommittedGenerationFacts {
    std::string provider, generation, catalog_provider, catalog_generation;
};
struct BoundGenerationFacts {
    std::string provider, generation, repository_generation;
    bool backend_ready;
};
struct GenerationDecision {
    ModuleCode code = ModuleCode::ok;
    bool ready = false;
};

using BindingPhase = jacquard::L3BindingPhase;
enum class BindingCode {
    ok,
    invalid,
    busy,
    stale,
    exhausted,
    foreign_owner,
    catalog_changed,
    effect_mismatch,
    backend_unready
};
struct BindingBegin {
    CommittedGenerationFacts facts;
    std::uint64_t mount, payload;
    std::string catalog_path;
};
struct BindingReceipt {
    BindingCode code = BindingCode::ok;
    std::uint64_t operation = 0, mount = 0, payload = 0;
    std::string provider{}, generation{};
};
struct BindingSettlement {
    BindingReceipt identity;
    bool success;
    std::string catalog_provider, catalog_generation, repository_generation, catalog_path;
    bool backend_ready;
};
inline std::optional<BindingPhase::State> binding_target(BindingPhase::State source,
                                                         BindingPhase::Event event) noexcept {
    auto edges = BindingPhase::edges();
    for (std::size_t i = 0; i < BindingPhase::kNumEdges; ++i)
        if (edges[i].from == source && edges[i].event == event)
            return edges[i].to;
    return {};
}
inline bool valid_catalog_path(std::string_view value) noexcept {
    return !value.empty() && value.find('\0') == value.npos;
}
// Catalog identity is a scoped value, separate from the shared selected
// provider. Borrowed contexts keep the same legacy per-service path scope.
enum class CatalogCode { ok, invalid, conflict, foreign_owner };
struct CatalogPath {
    std::string bytes;
    bool record = false;
};
struct CatalogReceipt {
    CatalogCode code;
};
template <bool affine> class L3CatalogIdentity final {
    const ThreadAffinity thread_{};
    std::optional<std::string> path_;

  public:
    [[nodiscard]] CatalogReceipt observe(CatalogPath value) {
        if constexpr (affine)
            if (!thread_.here())
                return {CatalogCode::foreign_owner};
        if (!valid_catalog_path(value.bytes))
            return {CatalogCode::invalid};
        if (path_ && *path_ != value.bytes)
            return {CatalogCode::conflict};
        if (value.record && !path_)
            path_.emplace(transfer::move(value).bytes);
        return {CatalogCode::ok};
    }
};
using ResidentL3CatalogIdentity = L3CatalogIdentity<true>;
using SerializedL3CatalogIdentity = L3CatalogIdentity<false>;

// Provider membership uses the same generated vacant/self/other ownership
// relation as module names, not a second transition graph. Selection is a
// value independent of membership: a committed provider may be temporarily
// absent; reads must not fall back to an unrelated provider.
template <bool affine> class L3Directory final {
    const ThreadAffinity thread_{};
    kernel::ModuleRoster<affine> roster_;
    std::string selected_ = "null_l3";
    BindingPhase::State phase_ = BindingPhase::State::Idle;
    struct Pending {
        BindingReceipt identity;
        std::string catalog_path;
    };
    std::optional<Pending> pending_;
    [[nodiscard]] bool on_owner() const noexcept {
        if constexpr (affine)
            return thread_.here();
        return true;
    }

  public:
    [[nodiscard]] ModuleReceipt validate(std::string id) const {
        if (!on_owner())
            return {ModuleCode::foreign_owner};
        if (!valid_provider_id(id))
            return {ModuleCode::invalid};
        auto current = roster_.lookup(transfer::move(id));
        if (current.code != ModuleCode::ok)
            return current;
        if (kernel::module_name_target(current.ticket ? kernel::ModuleNameRelation::State::Other
                                                      : kernel::ModuleNameRelation::State::Vacant,
                                       kernel::ModuleNameRelation::Event::Claim) !=
            kernel::ModuleNameRelation::State::Self)
            current.code = ModuleCode::duplicate;
        return current;
    }
    [[nodiscard]] ModuleReceipt claim(ModuleClaim value) {
        if (!on_owner())
            return {ModuleCode::foreign_owner};
        if (!valid_provider_id(value.id))
            return {ModuleCode::invalid};
        if (phase_ != BindingPhase::State::Idle)
            return {ModuleCode::busy};
        return roster_.claim(transfer::move(value));
    }
    [[nodiscard]] ModuleReceipt release(ModuleRelease value) {
        return roster_.release(transfer::move(value));
    }
    [[nodiscard]] ModuleReceipt lookup(std::string id) const {
        return roster_.lookup(transfer::move(id));
    }
    [[nodiscard]] ModuleView read() const {
        return roster_.read();
    }
    [[nodiscard]] ProviderSelectionReceipt selection() const {
        if (!on_owner())
            return {ModuleCode::foreign_owner, {}};
        return {ModuleCode::ok, selected_};
    }
    [[nodiscard]] GenerationDecision committed(CommittedGenerationFacts value) const {
        if (!on_owner())
            return {ModuleCode::foreign_owner};
        return {ModuleCode::ok, value.provider == value.catalog_provider &&
                                    value.generation == value.catalog_generation};
    }
    [[nodiscard]] GenerationDecision bound(BoundGenerationFacts value) const {
        if (!on_owner())
            return {ModuleCode::foreign_owner};
        return {ModuleCode::ok, value.generation == value.repository_generation &&
                                    value.backend_ready && selected_ == value.provider};
    }
    [[nodiscard]] BindingReceipt binding() const {
        if (!on_owner())
            return {BindingCode::foreign_owner};
        return pending_ ? pending_->identity : BindingReceipt{};
    }
    [[nodiscard]] BindingReceipt begin_binding(BindingBegin value) {
        if (!on_owner())
            return {BindingCode::foreign_owner};
        auto next = binding_target(phase_, BindingPhase::Event::Begin);
        if (!next || pending_)
            return {BindingCode::busy};
        if (!value.mount || !value.payload || value.facts.provider.empty() ||
            value.facts.generation.empty() || !valid_catalog_path(value.catalog_path) ||
            !committed(value.facts).ready)
            return {BindingCode::invalid};
        auto mount = roster_.lookup(value.facts.provider);
        if (mount.code != ModuleCode::ok)
            return {BindingCode::invalid};
        if (mount.ticket != value.mount || mount.payload != value.payload)
            return {BindingCode::stale};
        auto held = roster_.background({mount.ticket, kernel::ModuleWorkAction::acquire});
        if (held.code == ModuleCode::exhausted)
            return {BindingCode::exhausted};
        if (held.code != ModuleCode::ok || !held.token)
            return {BindingCode::invalid};
        pending_.emplace(Pending{{BindingCode::ok, held.token, mount.ticket, mount.payload,
                                  std::exchange(value.facts.provider, {}),
                                  std::exchange(value.facts.generation, {})},
                                 transfer::move(value).catalog_path});
        phase_ = *next;
        return pending_->identity;
    }
    [[nodiscard]] BindingReceipt settle_binding(BindingSettlement value) {
        if (!on_owner())
            return {BindingCode::foreign_owner};
        if (!pending_ || phase_ != BindingPhase::State::Binding)
            return {BindingCode::stale};
        auto const* pin = &pending_->identity;
        auto const* receipt = &value.identity;
        if (receipt->code != BindingCode::ok || receipt->operation != pin->operation ||
            receipt->mount != pin->mount || receipt->payload != pin->payload ||
            receipt->provider != pin->provider || receipt->generation != pin->generation)
            return {BindingCode::stale};
        auto mounted = roster_.lookup(pin->provider);
        if (mounted.code != ModuleCode::ok || mounted.ticket != pin->mount ||
            mounted.payload != pin->payload)
            return {BindingCode::stale};
        auto status = BindingCode::ok;
        if (value.success) {
            if (value.catalog_path != pending_->catalog_path ||
                value.catalog_provider != pin->provider ||
                value.catalog_generation != pin->generation)
                status = BindingCode::catalog_changed;
            else if (value.repository_generation != pin->generation)
                status = BindingCode::effect_mismatch;
            else if (!value.backend_ready)
                status = BindingCode::backend_unready;
        }
        auto commit = value.success && status == BindingCode::ok;
        auto next = binding_target(phase_, commit ? BindingPhase::Event::Commit
                                                  : BindingPhase::Event::Abort);
        if (!next)
            return {BindingCode::invalid};
        // Prepare return/selection values before releasing the exact work gate.
        auto result = *pin;
        result.code = status;
        auto closed =
            roster_.background({pin->mount, kernel::ModuleWorkAction::close, pin->operation});
        if (closed.code != ModuleCode::ok || closed.active != 0)
            return {BindingCode::invalid};
        if (commit)
            selected_.assign(std::exchange(pending_->identity.provider, {}));
        pending_.reset();
        phase_ = *next;
        return result;
    }
    [[nodiscard]] ProviderSelectionReceipt adopt(ProviderSelection value) {
        if (!on_owner())
            return {ModuleCode::foreign_owner, {}};
        if (phase_ != BindingPhase::State::Idle)
            return {ModuleCode::busy, {}};
        if (!value.if_default || (selected_ == "null_l3" && value.id != "null_l3"))
            selected_.assign(transfer::move(value).id);
        return selection();
    }
};
using ResidentL3Directory = L3Directory<true>;
using SerializedL3Directory = L3Directory<false>;
}
