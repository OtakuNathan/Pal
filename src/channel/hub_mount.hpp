#pragma once
#include "../include/pal_native/transfer.hpp"
#include "hub_access.hpp"

namespace pal::native_v1::channel {
// Common physical provider lifecycle. The caller supplies the exact
// setup, drain and join receipts; this owner never opens a transport.
enum class MountStage {
    discover,
    transition,
    transport_setup,
    register_transport,
    publish,
    withdraw,
    transport_cleanup,
    retire
};
struct MountFailure {
    MountStage stage;
    std::optional<HubCode> hub{}, compensation{};
};
struct MountCloseReceipt {
    bool ready = false;
    std::optional<MountFailure> failure;
};
class PhysicalHubMount final {
    using A = HubAction;
    using C = HubCode;
    using S = HubState;
    using Read = HubDirectoryAccess::ro_type;
    // The slot owns the only directory writer. Mutation helpers use its
    // token synchronously, with one checked access per operation. Neither
    // the token nor the directory can escape into a transport callback.
    std::optional<HubPin> pin_;
    std::optional<MountFailure> failure_;
    std::optional<MountCloseReceipt> closed_;

    [[nodiscard]] std::optional<MountFailure> step(HubDirectoryAccess* directory, MountStage stage,
                                                   A action, bool drained) {
        if (!pin_)
            return MountFailure{stage, C::stale};
        auto candidate = (*directory)->prepare({*pin_, {action, drained}});
        if (candidate.code != C::ok)
            return MountFailure{stage, candidate.code};
        if (!candidate.row || !candidate.row->lifecycle.ticket)
            return MountFailure{stage, C::unavailable};
        auto ticket = candidate.row->lifecycle.ticket;
        auto committed = (*directory)->commit({*pin_, {ticket, drained}});
        if (committed.code != C::ok) {
            auto reverted = (*directory)->abort({*pin_, {ticket, drained}});
            return MountFailure{stage, committed.code, reverted.code};
        }
        if (!committed.row || committed.row->lifecycle.ticket)
            return MountFailure{stage, C::unavailable};
        return {};
    }
    bool published(HubReceipt facts) const noexcept {
        return !failure_ && pin_ && !closed_ && facts.code == C::ok && !facts.ticket &&
               facts.value.state == S::Attached && facts.value.transport && facts.value.published;
    }
    void retain_failure(MountFailure value) {
        if (!failure_)
            failure_.emplace(transfer::move(value));
    }

  public:
    PhysicalHubMount() = default;
    PhysicalHubMount(PhysicalHubMount const&) = delete;
    PhysicalHubMount& operator=(PhysicalHubMount const&) = delete;
    [[nodiscard]] std::optional<std::string> endpoint() const {
        if (!pin_)
            return {};
        return pin_->endpoint;
    }
    [[nodiscard]] bool closed() const noexcept {
        return bool(closed_);
    }
    [[nodiscard]] HubReceipt lifecycle(Read directory) const noexcept {
        if (!pin_)
            return {};
        return directory->observe(pin_->endpoint, pin_->mount);
    }
    [[nodiscard]] bool admitted(Read directory) const noexcept {
        return published(lifecycle(transfer::move(directory)));
    }
    [[nodiscard]] std::optional<MountFailure> begin(HubDirectoryAccess* directory,
                                                    HubIdentity identity, bool drained) {
        if (pin_ || closed_)
            return MountFailure{MountStage::discover, C::busy};
        auto previous = (*directory)->lookup(identity.endpoint);
        if (previous.code != C::ok || previous.row)
            return MountFailure{MountStage::discover,
                                previous.code == C::ok ? C::busy : previous.code};
        auto claimed = (*directory)->ensure(transfer::move(identity));
        if (claimed.code != C::ok)
            return MountFailure{MountStage::discover, claimed.code};
        if (!claimed.created || !claimed.row || !claimed.row->pin.mount)
            return MountFailure{MountStage::discover, C::unavailable};
        pin_.emplace(std::exchange(claimed.row->pin, {}));
        return step(directory, MountStage::transition, A::BeginTransition, drained);
    }
    [[nodiscard]] MountFailure setup_failed(HubDirectoryAccess* directory, bool drained) {
        auto failed = step(directory, MountStage::transport_setup, A::TransitionFailed, drained);
        return {MountStage::transport_setup, {}, failed ? failed->hub : std::nullopt};
    }
    [[nodiscard]] std::optional<MountFailure> publish(HubDirectoryAccess* directory, bool drained) {
        if (auto fault =
                step(directory, MountStage::register_transport, A::RegisterTransport, drained))
            return fault;
        if (auto fault = step(directory, MountStage::publish, A::RequestPublish, drained))
            return fault;
        if (auto fault = step(directory, MountStage::publish, A::BeginDrain, drained))
            return fault;
        if (auto fault = step(directory, MountStage::publish, A::DrainComplete, drained))
            return fault;
        if (!published(lifecycle(directory->borrow_ro())))
            return MountFailure{MountStage::publish, C::unavailable};
        return {};
    }
    // Temporary withdrawal preserves the directory pin. Only permanent
    // shutdown uses BeginRemove and erases the logical endpoint.
    [[nodiscard]] std::optional<MountFailure> detach(HubDirectoryAccess* directory, bool joined) {
        if (!joined || failure_) {
            if (!joined)
                retain_failure({MountStage::transport_cleanup});
            return failure_;
        }
        auto current = lifecycle(directory->borrow_ro());
        if (current.code != C::ok || current.ticket)
            return MountFailure{MountStage::withdraw, C::stale};
        if (current.value.state != S::Transitioning)
            if (auto fault = step(directory, MountStage::transition, A::BeginTransition, true))
                return fault;
        if (current.value.transport)
            if (auto fault = step(directory, MountStage::retire, A::TransportRemoved, true))
                return fault;
        return step(directory, MountStage::retire, A::DetachComplete, true);
    }
    [[nodiscard]] std::optional<MountFailure> reconnect(HubDirectoryAccess* directory) {
        if (closed_ || failure_ || lifecycle(directory->borrow_ro()).value.state != S::Detached)
            return MountFailure{MountStage::transition, C::stale};
        return step(directory, MountStage::transition, A::BeginTransition, true);
    }
    void begin_close(HubDirectoryAccess* directory, bool drained) {
        if (closed_)
            return;
        auto observed = lifecycle(directory->borrow_ro());
        if (observed.code != C::ok || observed.ticket)
            retain_failure(
                {MountStage::withdraw, observed.code == C::ok ? C::busy : observed.code});
        if (!failure_ && pin_ && (observed.value.published || observed.value.intent))
            if (auto fault = step(directory, MountStage::withdraw, A::Withdraw, drained))
                retain_failure(transfer::move(fault).value());
        if (!failure_ && pin_ && observed.value.transport)
            if (auto fault = step(directory, MountStage::withdraw, A::BeginTransition, drained))
                retain_failure(transfer::move(fault).value());
    }
    [[nodiscard]] MountCloseReceipt finish_close(HubDirectoryAccess* directory, bool joined,
                                                 bool drained) {
        if (closed_)
            return *closed_;
        if (!joined) {
            auto fault = MountFailure{MountStage::transport_cleanup};
            if (!failure_ && pin_ &&
                lifecycle(directory->borrow_ro()).value.state == S::Transitioning)
                if (auto transition = step(directory, MountStage::transport_cleanup,
                                           A::TransitionFailed, drained);
                    transition && transition->hub)
                    fault.compensation.emplace(*transition->hub);
            retain_failure(transfer::move(fault));
        }
        if (!failure_ && pin_) {
            if (lifecycle(directory->borrow_ro()).value.transport)
                if (auto fault = step(directory, MountStage::retire, A::TransportRemoved, drained))
                    retain_failure(transfer::move(fault).value());
            if (!failure_)
                if (auto fault = step(directory, MountStage::retire, A::BeginRemove, drained))
                    retain_failure(transfer::move(fault).value());
            if (!failure_)
                if (auto fault = step(directory, MountStage::retire, A::RemoveComplete, drained))
                    retain_failure(transfer::move(fault).value());
            if (!failure_) {
                auto erased = (*directory)->erase(*pin_);
                if (erased.code != C::ok)
                    retain_failure({MountStage::retire, erased.code});
                else
                    pin_.reset();
            }
        }
        closed_.emplace(MountCloseReceipt{true, failure_});
        return *closed_;
    }
};
}
