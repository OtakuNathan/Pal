#pragma once
#include "../include/pal_native/transfer.hpp"
#include "package_publication.hpp"
#include "../config/package_retirement.hpp"
namespace pal::native_v1::bootstrap::package_removal {
namespace pkg = config::packages;
namespace rem = pkg::removal;
namespace lane = plugin_inventory_work;
using Open = package_publication::Open;
struct Apply {
    lease::access::exclusive_access<rem::Transaction, lease::access::shared> transaction;
    rem::Ticket ticket;
    std::optional<pkg::Failure> failure;
};
struct Work {
    using Result = std::variant<rem::Opened, rem::Receipt>;
    std::variant<Open, Apply> action;
    std::stop_token stop;
    Result apply();
};
using Joined = std::variant<Work::Result, int>;
using Done = std::function<void(rem::Receipt)>;
Enqueue submit(lane::QueuePort, lane::Port<Work::Result>, Work,
               std::function<void(Joined)>) noexcept;
struct Ports {
    std::function<Enqueue(lane::Port<Work::Result>, Work, std::function<void(Joined)>)> worker;
    std::function<Enqueue(rem::Ticket, std::string, Done)> change;
    std::function<void(std::string)> release;
    std::function<void(pkg::Failure)> report;
};
class Flow final {
    Ports ports_;
    lane::Slot<Work::Result> slot_;
    lane::Port<Work::Result> port_ = slot_.port();
    struct Attempt {
        Attempt(std::string id, std::stop_token token, lane::PrepareDone callback)
            : owner{}, job(transfer::move(id)), stop(token), done(transfer::move(callback)) {}
        rem::Owner owner;
        std::string job;
        std::stop_token stop;
        lane::PrepareDone done;
        std::optional<rem::Transaction> transaction;
        std::optional<rem::Ticket> pending;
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

        void joined(Joined) const;
        void advance(rem::Receipt) const;
    };
    CallbackWriter callback_writer_{lease::access::make_rw(*this)};
    Access const access_{&callback_writer_};
    lease::access::shared_access<Access const> callback_ = lease::access::make_ro(access_);
    void joined(Joined);
    void dispatch(rem::Step);
    void complete(pkg::Preparation);

  public:
    explicit Flow(Ports ports) : ports_(transfer::move(ports)) {}
    [[nodiscard]] Enqueue start(Open, std::stop_token, lane::PrepareDone);
    [[nodiscard]] bool busy() const {
        return active_.has_value();
    }
};
}
