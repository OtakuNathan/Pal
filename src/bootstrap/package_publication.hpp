#pragma once
#include "../include/pal_native/transfer.hpp"
#include "package_job_work.hpp"
#include "../config/package_transaction.hpp"
namespace pal::native_v1::bootstrap::package_publication {
namespace lane = plugin_inventory_work;
namespace pkg = config::packages;
namespace pub = pkg::publication;
struct Open {
    std::string root;
    pkg::Distribution distribution;
    pkg::job::Launch launch;
};
struct Apply {
    lease::access::exclusive_access<pub::Transaction, lease::access::shared> transaction;
    std::variant<pub::Ticket, pub::Closed> action;
    pub::Activation activation;
};
struct Work {
    using Result = std::variant<pub::Opened, pub::Receipt, pkg::Outcome>;
    std::variant<Open, Apply> action;
    std::stop_token stop;
    Result apply();
};
using Joined = std::variant<Work::Result, int>;
using Worker = std::function<Enqueue(lane::Port<Work::Result>, Work, std::function<void(Joined)>)>;
Enqueue submit(lane::QueuePort, lane::Port<Work::Result>, Work,
               std::function<void(Joined)>) noexcept;
struct Change {
    pub::Ticket ticket;
    pkg::Record identity;
    pub::Membership prior;
    bool replacing;
};
using Changed = std::variant<pub::Membership, pub::Activation, pub::Success, pkg::Failure>;
using ChangedDone = std::function<void(Changed)>;
struct Ports {
    Worker worker;
    std::function<Enqueue(Change, ChangedDone)> change;
    std::function<void(std::string)> release;
    std::function<void(pkg::Failure)> report;
};
// Resident owns one stable flow through all foreground/background joins.
// The worker holds exclusive access only while the owner's slot is busy.
class Flow final {
    Ports ports_;
    lane::Slot<Work::Result> slot_;
    lane::Port<Work::Result> port_ = slot_.port();
    struct Attempt {
        Attempt(std::string id, std::stop_token token, lane::PrepareDone callback)
            : owner{}, job(transfer::move(id)), stop(token), done(transfer::move(callback)) {}
        pub::Owner owner;
        std::string job;
        std::optional<pub::Membership> prior;
        pub::Activation activation = pub::Activation::installed_inactive;
        std::optional<pub::Transaction> transaction;
        std::optional<pub::Ticket> pending;
        std::stop_token stop;
        lane::PrepareDone done;
    };
    std::optional<Attempt> active_;
    // Receivers borrow the endpoint. The nonmovable loop owner retains
    // its only writer and joins callbacks before releasing that writer.
    using CallbackWriter = lease::access::exclusive_access<Flow>;
    class Access final {
        CallbackWriter* const writer_;

      public:
        explicit Access(CallbackWriter* writer) noexcept : writer_(writer) {}
        Access(Access const&) = delete;

        void joined(Joined value) const;
        void changed(pub::Ticket, Changed) const;
    };
    CallbackWriter callback_writer_{lease::access::make_rw(*this)};
    Access const access_{&callback_writer_};
    lease::access::shared_access<Access const> callback_ = lease::access::make_ro(access_);
    void joined(Joined);
    void changed(pub::Ticket, Changed);
    void dispatch(pub::Step);
    void complete(pkg::Preparation);

  public:
    explicit Flow(Ports ports) : ports_(transfer::move(ports)) {}
    [[nodiscard]] Enqueue start(Open, std::stop_token, lane::PrepareDone);
    [[nodiscard]] bool busy() const {
        return active_.has_value();
    }
};
}
