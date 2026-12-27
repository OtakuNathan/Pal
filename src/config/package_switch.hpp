#pragma once
#include "../include/pal_native/transfer.hpp"
#include "package_inventory.hpp"
#define SM_DEF "package_switch_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::config::packages::publication {
using Phase = jacquard::PackageSwitchPhase;
using Effect = Phase::State;
using Event = Phase::Event;
// Each effect occurs at most once per attempt. The job id alone is not
// sufficient to accept a continuation from a previous effect.
struct Ticket {
    std::string job;
    Effect effect;
};
struct AppliedError {
    Failure failure;
};
struct Success {};
struct Receipt {
    Ticket ticket;
    std::variant<Success, Failure, AppliedError> result;
};
struct Issue {
    Effect effect;
    Failure failure;
};
struct Closed {
    bool installed, activated;
    std::vector<Issue> issues;
    [[nodiscard]] bool confirmed() const {
        return installed && activated && issues.empty();
    }
};
enum class Rejected { invalid, stale };
using Step = std::variant<Rejected, Ticket, Closed>;
class Owner final {
    std::string id_;
    Effect effect_ = Effect::Withdraw;
    Closed outcome_{};

  public:
    Owner() = default;
    Owner(Owner const&) = delete;
    Owner& operator=(Owner const&) = delete;
    [[nodiscard]] Step begin(std::string id) {
        if (!id_.empty() || !job_id(id))
            return Rejected::invalid;
        id_.assign(transfer::move(id));
        return Ticket{id_, effect_};
    }
    [[nodiscard]] Step receive(Receipt receipt) {
        if (id_.empty() || effect_ == Effect::Done || receipt.ticket.job != id_ ||
            receipt.ticket.effect != effect_)
            return Rejected::stale;
        bool failed = std::holds_alternative<Failure>(receipt.result);
        bool applied = std::holds_alternative<AppliedError>(receipt.result);
        auto event = failed ? Event::Fail : applied ? Event::AppliedError : Event::Ok;
        for (auto edge : Phase::Tab::kEdges) {
            if (edge.from != effect_ || edge.event != event)
                continue;
            if (failed || applied)
                outcome_.issues.push_back(
                    {effect_,
                     failed ? std::get<Failure>(transfer::move(receipt).result)
                            : std::get<AppliedError>(transfer::move(receipt).result).failure});
            if (effect_ == Effect::Publish)
                outcome_.installed = !failed;
            if (effect_ == Effect::Revert)
                outcome_.installed = failed;
            if (effect_ == Effect::Activate)
                outcome_.activated = event == Event::Ok;
            effect_ = edge.to;
            if (effect_ == Effect::Done)
                return std::exchange(outcome_, {});
            return Ticket{id_, effect_};
        }
        return Rejected::invalid;
    }
};
}
