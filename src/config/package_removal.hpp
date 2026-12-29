#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "package_inventory.hpp"
#define SM_DEF "package_removal_phase.inc"
#include "jacquard/machine.hpp"
namespace pal::native_v1::config::packages::removal {
using Phase = jacquard::PackageRemovalPhase;
using Effect = Phase::State;
using Event = Phase::Event;
struct Ticket {
    std::string job;
    Effect effect;
};
struct Success {};
struct CommittedError {
    Failure error;
};
struct Receipt {
    Ticket ticket;
    std::variant<Success, Failure, CommittedError> result;
};
enum class Rejected { invalid, stale };
struct Closed {
    std::optional<Failure> failure;
};
using Step = std::variant<Ticket, Closed, Rejected>;
// One job owns an attempt. A retry gets a fresh job id and may resume
// the same durable removal operation. Never correlate on operation alone.
class Owner final {
    std::string job_;
    Effect effect_ = Effect::Reserve;
    std::optional<Failure> failure_;

  public:
    Owner() = default;
    Owner(Owner const&) = delete;
    Owner& operator=(Owner const&) = delete;
    [[nodiscard]] Step begin(std::string id) {
        if (!job_.empty() || !job_id(id))
            return Rejected::invalid;
        job_.assign(transfer::move(id));
        return Ticket{job_, effect_};
    }
    [[nodiscard]] std::optional<Failure> failure() const {
        return failure_;
    }
    [[nodiscard]] Step receive(Receipt receipt) {
        if (job_.empty() || effect_ == Effect::Done || receipt.ticket.job != job_ ||
            receipt.ticket.effect != effect_)
            return Rejected::stale;
        auto failed = std::get_if<Failure>(&receipt.result);
        auto committed = std::get_if<CommittedError>(&receipt.result);
        auto event = committed ? Event::CommittedError : failed ? Event::Fail : Event::Ok;
        for (auto edge : Phase::Tab::kEdges) {
            if (edge.from != effect_ || edge.event != event)
                continue;
            if (failed || committed) {
                auto error =
                    committed ? std::exchange(committed->error, {}) : std::exchange(*failed, {});
                if (!failure_)
                    failure_.emplace(transfer::move(error));
                else
                    failure_->diagnostic += "; " + error.diagnostic;
            }
            effect_ = edge.to;
            if (effect_ == Effect::Done)
                return Closed{std::exchange(failure_, {})};
            return Ticket{job_, effect_};
        }
        return Rejected::invalid;
    }
};
}
