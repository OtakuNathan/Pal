#pragma once
#include "../include/pal_native/transfer.hpp"
#include "package_job_work.hpp"
#include "package_completion.hpp"
#include <deque>
#include <map>
#include <set>

namespace pal::native_v1::bootstrap::package_runtime {
namespace pkg = config::packages;
namespace job = pkg::job;
namespace lane = plugin_inventory_work;
using Done = lane::ReadDone;
using Read =
    std::function<Enqueue(lane::Port<pkg::Outcome>, pkg::Jobs, std::optional<std::string>, Done)>;
using Write = std::function<Enqueue(lane::Port<job::Stored>, job::Write, lane::WriteDone)>;
using Timer = std::function<CacheTimerAdmission(std::uint64_t, ReceiptSink<TimerReceipt>)>;
using Cancel = std::function<bool(std::uint64_t)>;
// Only InstallBusy, produced before acquiring the package fence, can
// authorize another submission. A Failure is terminal regardless of errno.
using Execute = std::function<Enqueue(job::Launch, lane::PrepareDone)>;
using SubmitPrepare = std::function<Enqueue(lane::Port<pkg::Preparation>, job::Prepare,
                                            std::stop_token, lane::PrepareDone)>;
using Notify = std::function<std::optional<pkg::Failure>(job::Notify)>;
struct Ports {
    Read read;
    Write write;
    Timer schedule;
    Cancel cancel;
    std::function<void(pkg::Failure)> report;
    std::function<void()> idle;
};
struct Request {
    job::Operation operation;
    unsigned wait_ms;
    Execute execute;
    Notify notify;
    std::function<void()> stop;
};
// The resident loop retains this object until all admitted receipts drain.
// Only the Jacquard owner decides when a launch, write or notification is due.
class Service final {
    // A callback port and its owner need distinct Lease root addresses.
    Ports ports_;
    // Receivers borrow the endpoint. The nonmovable loop owner retains
    // its only writer and joins callbacks before releasing that writer.
    using CallbackWriter = lease::access::exclusive_access<Service>;
    class Access final {
        CallbackWriter* const writer_;

      public:
        explicit Access(CallbackWriter* writer) noexcept : writer_(writer) {}
        Access(Access const&) = delete;

        void stored(job::Stored receipt) const;
        void attempted(std::string id, std::uint64_t ticket, pkg::Preparation value) const;
        void timer(TimerReceipt receipt) const;
        std::optional<pkg::Failure> notified(job::Notify notice, package_completion::Origin origin,
                                             std::function<void()> wake) const;
        void observed(Done done, pkg::Outcome result) const;
    };
    CallbackWriter callback_writer_{lease::access::make_rw(*this)};
    Access const access_{&callback_writer_};
    lease::access::shared_access<Access const> port_ = lease::access::make_ro(access_);
    struct Attempt {
        Attempt(std::string key, Done delivered, Request request)
            : owner{}, id(transfer::move(key)), reply(transfer::move(delivered)),
              execute(std::exchange(request.execute, {})),
              notify(std::exchange(request.notify, {})) {
            if (request.stop)
                stop.emplace(transfer::move(request).stop);
        }
        job::Owner owner;
        std::string id;
        Done reply;
        std::optional<Execute> execute;
        Notify notify;
        std::optional<std::function<void()>> stop;
        std::uint64_t deadline{}, retry{}, ticket{};
        std::optional<job::Launch> launch;
    };
    struct ReadSlot {
        lane::ReadSlot slot;
        lane::Port<pkg::Outcome> port = slot.port();
    };
    std::optional<Attempt> active_;
    package_completion::Queue notices_;
    lane::PrepareSlot preparation_;
    lane::Port<pkg::Preparation> preparation_port_ = preparation_.port();
    lane::WriteSlot writer_;
    lane::Port<job::Stored> writer_port_ = writer_.port();
    std::deque<ReadSlot> readers_;
    std::size_t pending_reads_{};
    std::map<std::uint64_t, Done> waiters_;
    // Cancelling disarms delivery authority immediately. The resident
    // still owes a terminal timer receipt before this owner can retire.
    std::set<std::uint64_t> retiring_timers_;
    void retire(std::uint64_t id);
    bool stopping_{};
    void dispatch(job::Step step);
    void store(job::Write request);
    void launch(job::Launch request);
    void submit();
    void attempted(std::string id, std::uint64_t ticket, pkg::Preparation value);
    void complete(std::string id, pkg::Outcome value);
    void expire(TimerReceipt receipt);
    void read(pkg::Jobs query, Done done);
    void finish(pkg::Outcome result);
    void signal_idle();
    void report(pkg::Failure failure);

  public:
    explicit Service(Ports ports) : ports_(transfer::move(ports)) {}
    Service(Service const&) = delete;
    Service& operator=(Service const&) = delete;
    [[nodiscard]] bool busy() const noexcept {
        return bool(active_) || pending_reads_ != 0 || !retiring_timers_.empty();
    }
    [[nodiscard]] Enqueue start(Request request, Done reply);
    [[nodiscard]] Enqueue prepare(job::Prepare request, unsigned wait_ms, SubmitPrepare submit,
                                  Notify notify, Done reply);
    [[nodiscard]] Notify notifier(package_completion::Origin origin, std::function<void()> wake);
    void delivered(package_completion::Stamp stamp, std::string scope);
    [[nodiscard]] std::optional<package_completion::Stamp> next_notice() const {
        return notices_.next();
    }
    [[nodiscard]] std::optional<package_completion::Observation>
    claim_notice(package_completion::Stamp stamp) {
        return notices_.claim(transfer::move(stamp));
    }
    void inspect(pkg::Jobs query, unsigned wait_ms, Done done);
    void stop();
};
}
