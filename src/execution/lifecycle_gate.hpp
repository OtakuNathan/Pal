#pragma once
#include "registry_authority.hpp"
#include <lease/lease.hpp>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <vector>
#include <algorithm>
#define SM_DEF "lifecycle_gate_phase.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "lifecycle_ticket_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::execution {
struct GateMachine final : jacquard::ExecutionGatePhase::Machine<GateMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, GateMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
struct TicketMachine final : jacquard::ExecutionGateTicket::Machine<TicketMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, TicketMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(GateMachine::validate_rulebook());
static_assert(TicketMachine::validate_rulebook());

// Only a non-waiting transport receipt is permitted; never a user handler.
// A failed delivery means no caller can hold the granted lease.
class GrantNotice {
  public:
    virtual ~GrantNotice() = default;
    [[nodiscard]] virtual bool deliver(GateCode) noexcept = 0;
};

// All mutating calls run on one FF owner. Queue/occupancy state is not
// shared with producers. The release path pumps the waiting writers first.
class GateAuthority final {
  public:
    using RegistryRead = lease::access::shared_access<RegistryAuthority>;

  private:
    struct Entry {
        GateMode mode;
        MountNumber mount;
        TicketMachine phase;
        std::unique_ptr<GrantNotice> notice;
        std::size_t workers = 0;
    };
    GateMachine phase_;
    std::map<std::uint64_t, Entry> tickets_;
    std::deque<std::uint64_t> readers_waiting_, writers_waiting_;
    struct Refusal {
        std::unique_ptr<GrantNotice> notice;
        GateCode code;
    };
    std::vector<Refusal> refusals_;
    std::size_t readers_ = 0;
    std::uint64_t writer_ = 0, lost_ = 0;
    [[nodiscard]] GateCode release_one(std::uint64_t id) noexcept {
        auto it = tickets_.find(id);
        if (it == tickets_.end())
            return GateCode::wrong_ticket;
        auto& entry = it->second;
        if (entry.phase.state() != TicketMachine::State::Granted)
            return GateCode::wrong_phase;
        if (entry.workers)
            return GateCode::busy;
        if (entry.mode == GateMode::shared) {
            if (!readers_ || phase_.state() != GateMachine::State::Shared)
                return GateCode::wrong_phase;
            auto accepted = readers_ == 1 ? phase_.dispatch<GateMachine::Event::LastReader>()
                                          : phase_.dispatch<GateMachine::Event::ReleaseReader>();
            if (!accepted)
                return GateCode::wrong_phase;
            --readers_;
        } else {
            if (writer_ != id || phase_.state() != GateMachine::State::Exclusive)
                return GateCode::wrong_phase;
            if (!phase_.dispatch<GateMachine::Event::ReleaseWriter>())
                return GateCode::wrong_phase;
            writer_ = 0;
        }
        if (!entry.phase.dispatch<TicketMachine::Event::Release>())
            return GateCode::wrong_phase;
        tickets_.erase(it);
        return GateCode::ok;
    }
    [[nodiscard]] GateCode grant(RegistryRead registry, std::uint64_t id) noexcept {
        auto it = tickets_.find(id);
        if (it == tickets_.end() || it->second.phase.state() != TicketMachine::State::Queued)
            return GateCode::wrong_phase;
        auto& entry = it->second;
        if (entry.mount.value) {
            auto code = registry->admit(entry.mount);
            if (code != GateCode::ok) {
                if (!entry.phase.dispatch<TicketMachine::Event::Refuse>())
                    return GateCode::wrong_phase;
                refusals_.push_back({std::move(entry.notice), code});
                tickets_.erase(it);
                return GateCode::ok;
            }
        }
        if (entry.mode == GateMode::shared) {
            bool accepted = phase_.state() == GateMachine::State::Idle
                                ? phase_.dispatch<GateMachine::Event::FirstReader>()
                                : phase_.dispatch<GateMachine::Event::MoreReader>();
            if (!accepted)
                return GateCode::wrong_phase;
            ++readers_;
        } else {
            if (!phase_.dispatch<GateMachine::Event::Writer>())
                return GateCode::wrong_phase;
            writer_ = id;
        }
        if (!entry.phase.dispatch<TicketMachine::Event::Grant>())
            return GateCode::wrong_phase;
        auto notice = std::move(entry.notice);
        if (notice->deliver(GateCode::ok))
            return GateCode::ok;
        ++lost_;
        return release_one(id);
    }
    [[nodiscard]] GateCode pump(RegistryRead registry) noexcept {
        while (phase_.state() != GateMachine::State::Exclusive) {
            if (!writers_waiting_.empty()) {
                if (phase_.state() != GateMachine::State::Idle)
                    return GateCode::ok;
                auto id = writers_waiting_.front();
                writers_waiting_.pop_front();
                auto result = grant(registry, id);
                if (result != GateCode::ok)
                    return result;
            } else if (!readers_waiting_.empty()) {
                auto id = readers_waiting_.front();
                readers_waiting_.pop_front();
                auto result = grant(registry, id);
                if (result != GateCode::ok)
                    return result;
            } else
                break;
        }
        return GateCode::ok;
    }

  public:
    explicit GateAuthority(std::size_t refusal_capacity = 0) {
        refusals_.reserve(refusal_capacity);
    }
    GateAuthority(GateAuthority const&) = delete;
    GateAuthority& operator=(GateAuthority const&) = delete;
    [[nodiscard]] std::size_t size() const noexcept {
        return tickets_.size();
    }
    // A terminal refusal permits the receiver to close the lane immediately.
    // Publish it only after the owner has returned the retired tickets' credits.
    void publish_refusals() noexcept {
        for (auto& refusal : refusals_)
            if (!refusal.notice->deliver(refusal.code))
                ++lost_;
        refusals_.clear();
    }
    [[nodiscard]] GateSnapshot snapshot() const noexcept {
        return {
            GateCode::ok, readers_, bool(writer_), readers_waiting_.size(), writers_waiting_.size(),
            lost_};
    }
    [[nodiscard]] GateCode request(RegistryRead registry, GateTicketNumber ticket, GateMode mode,
                                   std::unique_ptr<GrantNotice> notice, MountNumber mount = {}) {
        if (!notice)
            return GateCode::invalid;
        if (!ticket.value || (mode != GateMode::shared && mode != GateMode::exclusive) ||
            tickets_.contains(ticket.value)) {
            refusals_.push_back({std::move(notice), GateCode::invalid});
            return GateCode::invalid;
        }
        tickets_.try_emplace(ticket.value, Entry{mode, mount, {}, std::move(notice)});
        (mode == GateMode::exclusive ? writers_waiting_ : readers_waiting_).push_back(ticket.value);
        return pump(std::move(registry));
    }
    [[nodiscard]] GateCode attach_worker(GateTicketNumber ticket) noexcept {
        auto found = tickets_.find(ticket.value);
        if (found == tickets_.end())
            return GateCode::wrong_ticket;
        if (found->second.phase.state() != TicketMachine::State::Granted)
            return GateCode::wrong_phase;
        ++found->second.workers;
        return GateCode::ok;
    }
    [[nodiscard]] GateCode detach_worker(GateTicketNumber ticket) noexcept {
        auto found = tickets_.find(ticket.value);
        if (found == tickets_.end())
            return GateCode::wrong_ticket;
        if (found->second.phase.state() != TicketMachine::State::Granted || !found->second.workers)
            return GateCode::wrong_phase;
        --found->second.workers;
        return GateCode::ok;
    }
    [[nodiscard]] GateCode release(RegistryRead registry, GateTicketNumber ticket) noexcept {
        auto result = release_one(ticket.value);
        return result == GateCode::ok ? pump(std::move(registry)) : result;
    }
    // Exceptional receipt-channel failure: a caller that has not entered
    // its body may explicitly relinquish either a queued or granted lease.
    [[nodiscard]] GateCode abandon(RegistryRead registry, GateTicketNumber ticket) noexcept {
        auto it = tickets_.find(ticket.value);
        if (it == tickets_.end())
            return GateCode::wrong_ticket;
        if (it->second.phase.state() == TicketMachine::State::Granted)
            return release(std::move(registry), ticket);
        if (it->second.phase.state() != TicketMachine::State::Queued)
            return GateCode::wrong_phase;
        auto& queue = it->second.mode == GateMode::shared ? readers_waiting_ : writers_waiting_;
        auto found = std::find(queue.begin(), queue.end(), ticket.value);
        if (found == queue.end())
            return GateCode::wrong_phase;
        if (!it->second.phase.dispatch<TicketMachine::Event::Refuse>())
            return GateCode::wrong_phase;
        queue.erase(found);
        // The caller explicitly relinquished the receipt; no grant is issued.
        tickets_.erase(it);
        return pump(std::move(registry));
    }
    // Called only after FF closes its ingress and drains accepted commands.
    // Refuse queued leases; report, rather than pretend, any live grant.
    [[nodiscard]] GateCode shutdown() noexcept {
        for (auto it = tickets_.begin(); it != tickets_.end();) {
            if (it->second.phase.state() == TicketMachine::State::Queued) {
                if (!it->second.phase.dispatch<TicketMachine::Event::Refuse>())
                    return GateCode::wrong_phase;
                refusals_.push_back({std::move(it->second.notice), GateCode::closed});
                it = tickets_.erase(it);
            } else
                ++it;
        }
        readers_waiting_.clear();
        writers_waiting_.clear();
        return tickets_.empty() ? GateCode::ok : GateCode::busy;
    }
};
}
