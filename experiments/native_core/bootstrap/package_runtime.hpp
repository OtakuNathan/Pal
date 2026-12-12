#pragma once
#include "package_job_work.hpp"
#include <deque>
#include <map>
#include <set>

namespace pal::native_v1::bootstrap::package_runtime {
namespace pkg = config::packages;
namespace job = pkg::job;
namespace lane = plugin_inventory_work;
using Done = lane::ReadDone;
using Read = std::function<Enqueue(lane::Port<pkg::Outcome>, pkg::Jobs, std::optional<std::string>, Done)>;
using Write = std::function<Enqueue(lane::Port<job::Stored>, job::Write, lane::WriteDone)>;
using Timer = std::function<CacheTimerAdmission(std::uint64_t, ReceiptSink<TimerReceipt>)>;
using Cancel = std::function<bool(std::uint64_t)>;
using Execute = std::function<Enqueue(job::Launch, Done)>;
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
  struct Access {
    mutable lease::access::exclusive_access<Service> owner;
    void stored(job::Stored receipt) const;
    void completed(std::string id, pkg::Outcome value) const;
    void timer(TimerReceipt receipt) const;
    void observed(Done done, pkg::Outcome result) const;
  };
  Access access_{lease::access::make_rw(*this)};
  lease::access::shared_access<Access const> port_ = lease::access::make_ro(std::as_const(access_));
  struct Attempt {
    job::Owner owner;
    std::string id;
    Done reply;
    Execute execute;
    Notify notify;
    std::function<void()> stop;
    std::uint64_t deadline{};
  };
  struct ReadSlot {
    lane::ReadSlot slot;
    lane::Port<pkg::Outcome> port = lease::access::make_ro(std::as_const(slot));
  };
  std::optional<Attempt> active_;
  lane::WriteSlot writer_;
  lane::Port<job::Stored> writer_port_ = lease::access::make_ro(std::as_const(writer_));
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
  void complete(std::string id, pkg::Outcome value);
  void expire(TimerReceipt receipt);
  void read(pkg::Jobs query, Done done);
  void finish(pkg::Outcome result);
  void signal_idle();
  void report(pkg::Failure failure);

public:
  explicit Service(Ports ports) : ports_(std::move(ports)) {}
  Service(Service const&) = delete;
  Service& operator=(Service const&) = delete;
  [[nodiscard]] bool busy() const noexcept { return bool(active_) || pending_reads_ != 0 || !retiring_timers_.empty(); }
  [[nodiscard]] Enqueue start(Request request, Done reply);
  void inspect(pkg::Jobs query, unsigned wait_ms, Done done);
  void stop();
};
}
