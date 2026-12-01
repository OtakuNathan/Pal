#pragma once
#include "worker_authority.hpp"
#include "logical_state.hpp"
#include "snapshot_ledger.hpp"
#include <uv.h>
#if __has_include(<flux_foundry/executor/uv_executor.h>)
#include <flux_foundry/executor/uv_executor.h>
#else
#include <executor/uv_executor.h>
#endif
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <exception>
#include <fcntl.h>
#include <limits>
#include <optional>
#include <semaphore>
#include <sys/socket.h>
#include <unistd.h>

namespace pal::native_v1::execution {
// The compatibility caller owns the other socket endpoint. The FF owner
// never touches a Python object/GIL and never waits while delivering a grant.
class SocketNotice final : public GrantNotice {
  int fd_;

public:
  explicit SocketNotice(int fd) noexcept : fd_(fd) {}
  ~SocketNotice() override {
    if(fd_ >= 0) ::close(fd_);
  }
  [[nodiscard]] bool deliver(GateCode code) noexcept override {
    unsigned char byte = static_cast<unsigned char>(code);
    int flags = MSG_DONTWAIT;
#ifdef MSG_NOSIGNAL
    flags |= MSG_NOSIGNAL;
#endif
    ssize_t sent;
    do { sent = ::send(fd_, &byte, 1, flags); } while(sent < 0 && errno == EINTR);
    return sent == 1;
  }
};

class GateLane final {
  using Executor = flux_foundry::uv_executor;
  using Task = flux_foundry::task_wrapper_sbo;
  static constexpr std::size_t max_capacity = 8192;
  const std::size_t capacity_, worker_capacity_;
  uv_loop_t loop_{};
  uv_thread_t thread_{};
  bool started_ = false, joined_ = false;
  std::binary_semaphore ready_{0};
  std::optional<Executor> executor_;
  RegistryAuthority registry_;
  GateAuthority authority_{registry_};
  WorkerAuthority workers_;
  logical::StorePool logical_;
  snapshots::Pool snapshots_;
  GateCode init_ = GateCode::unavailable, exit_ = GateCode::ok;
  // Transport-only capacity credits and close bit in one CAS domain.
  // A quiescent close cannot transiently reject a live lease's release.
  static constexpr std::uint64_t stop = std::uint64_t{1} << 63;
  static constexpr unsigned requests_shift = 0, completions_shift = 16, inspection_shift = 32, registry_shift = 37, workers_shift = 42, logical_shift = 58;
  static constexpr std::uint64_t field_mask(unsigned shift) noexcept {
    return shift == inspection_shift || shift == registry_shift || shift == logical_shift ? 0x1f : 0xffff;
  }
  static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
  std::atomic<std::uint64_t> admission_{0}, next_{1};
  [[nodiscard]] bool closing() const noexcept { return admission_.load(std::memory_order_acquire) & stop; }
  [[nodiscard]] bool reserve(unsigned shift, std::size_t bound) noexcept {
    auto current = admission_.load(std::memory_order_acquire);
    while(!(current & stop) && ((current >> shift) & field_mask(shift)) < bound) {
      if(admission_.compare_exchange_weak(current, current + (std::uint64_t{1} << shift), std::memory_order_acq_rel, std::memory_order_acquire)) return true;
    }
    return false;
  }
  void return_credit(unsigned shift, std::size_t count = 1) noexcept {
    admission_.fetch_sub(static_cast<std::uint64_t>(count) << shift, std::memory_order_release);
  }
  [[nodiscard]] GateTicketNumber next_ticket() noexcept {
    auto current = next_.load(std::memory_order_relaxed);
    while(current) {
      if(next_.compare_exchange_weak(current, current + 1, std::memory_order_relaxed)) return {current};
    }
    return {};
  }
  static void thread_entry(void* opaque) noexcept { static_cast<GateLane*>(opaque)->run(); }
  void run() noexcept {
    if(uv_loop_init(&loop_) != 0) {
      ready_.release();
      return;
    }
    executor_.emplace(std::nothrow, &loop_, capacity_ * 2 + worker_capacity_ * 2 + 96, 32);
    if(executor_->error() != 0) {
      executor_.reset();
      (void)uv_loop_close(&loop_);
      ready_.release();
      return;
    }
    init_ = GateCode::ok;
    ready_.release();
    (void)uv_run(&loop_, UV_RUN_DEFAULT);
    exit_ = authority_.shutdown();
    if(exit_ != GateCode::ok) std::fprintf(stderr, "native execution gate stopped with unbalanced leases (status %d)\n", static_cast<int>(exit_));
    if(workers_.size()) {
      exit_ = GateCode::busy;
      std::fputs("native execution owner stopped with unjoined workers\n", stderr);
    }
    if(snapshots_.close_all() != snapshots::Code::ok) {
      exit_ = GateCode::busy;
      std::fputs("native snapshot owner teardown failed\n", stderr);
    }
    if(logical_.close_all() != logical::Code::ok) {
      exit_ = GateCode::wrong_phase;
      std::fputs("native logical owner teardown failed\n", stderr);
    }
    if(uv_loop_close(&loop_) != 0) {
      exit_ = GateCode::io_error;
      std::fputs("native execution gate loop close failed\n", stderr);
    }
  }
  template <class R, class F> [[nodiscard]] R command(F fn, R closed, R busy, unsigned shift) noexcept {
    if(init_ != GateCode::ok || closing()) return closed;
    if(!reserve(shift, shift == completions_shift ? capacity_ + worker_capacity_ * 2 : 16)) return closing() ? closed : busy;
    struct Receipt {
      std::binary_semaphore done{0};
      R result;
    };
    // The producer can wake before semaphore release has returned. Both
    // parties retain the receipt through that actual operation's lifetime;
    // the gate's mutable authority remains exclusively on the FF owner.
    auto receipt = std::make_shared<Receipt>();
    receipt->result = closed;
    Task task{[this, receipt, fn = std::move(fn)]() mutable noexcept {
      receipt->result = fn(authority_);
      receipt->done.release();
    }};
    if(executor_->try_dispatch_batch(&task, 1) != 1) {
      return_credit(shift);
      return busy;
    }
    receipt->done.acquire();
    return_credit(shift);
    return std::move(receipt->result);
  }
  [[nodiscard]] GateCode finish(GateTicketNumber ticket, bool abandon) noexcept {
    return command<GateCode>(
        [this, ticket, abandon](GateAuthority& owner) noexcept {
          auto before = owner.size();
          auto code = abandon ? owner.abandon(ticket) : owner.release(ticket);
          auto after = owner.size();
          return_credit(requests_shift, before - after);
          return code;
        },
        GateCode::closed, GateCode::full, completions_shift);
  }
  [[nodiscard]] GateCode force_stop() noexcept {
    if(!started_ || joined_) return exit_;
    admission_.fetch_or(stop, std::memory_order_acq_rel);
    if(executor_) executor_->close();
    if(uv_thread_join(&thread_) != 0) {
      std::fputs("native execution gate thread join failed\n", stderr);
      return GateCode::io_error;
    }
    joined_ = true;
    return exit_;
  }

public:
  explicit GateLane(std::size_t capacity, std::size_t worker_capacity = 0) noexcept : capacity_(capacity), worker_capacity_(worker_capacity) {
    if(!capacity_ || capacity_ > max_capacity || worker_capacity_ > capacity_) {
      init_ = GateCode::invalid;
      return;
    }
    if(uv_thread_create(&thread_, &GateLane::thread_entry, this) != 0) return;
    started_ = true;
    ready_.acquire();
  }
  GateLane(GateLane const&) = delete;
  GateLane& operator=(GateLane const&) = delete;
  ~GateLane() {
    // An unjoined thread may still access this lane. A destructor cannot
    // recover from an OS join failure by destroying its borrowed storage.
    (void)force_stop();
    if(started_ && !joined_) std::terminate();
  }
  [[nodiscard]] GateCode status() const noexcept { return init_; }

  [[nodiscard]] logical::Receipt<logical::StoreNumber> logical_create() noexcept {
    using R = logical::Receipt<logical::StoreNumber>;
    return command<R>([this](GateAuthority&) noexcept { return logical_.create(); }, R{logical::Code::closed}, R{logical::Code::full}, logical_shift);
  }
  [[nodiscard]] logical::Status logical_retire(logical::StoreNumber id) noexcept {
    using R = logical::Status;
    return command<R>([this, id](GateAuthority&) noexcept { return logical_.retire(id); }, R{logical::Code::closed}, R{logical::Code::full}, logical_shift);
  }
  template <class R, class F> [[nodiscard]] R logical_call(logical::StoreNumber id, F fn) noexcept {
    return command<R>([this, id, fn = std::move(fn)](GateAuthority&) mutable noexcept { return logical_.apply<R>(id, std::move(fn)); },
                      R{logical::Code::closed}, R{logical::Code::full}, logical_shift);
  }
  template <class R, class F> [[nodiscard]] R logical_read(logical::StoreNumber id, F fn) noexcept {
    return command<R>([this, id, fn = std::move(fn)](GateAuthority&) mutable noexcept { return logical_.inspect<R>(id, std::move(fn)); },
                      R{logical::Code::closed}, R{logical::Code::full}, logical_shift);
  }
  [[nodiscard]] snapshots::Receipt<snapshots::LedgerNumber> snapshot_create(std::string root) noexcept {
    using R = snapshots::Receipt<snapshots::LedgerNumber>;
    return command<R>([this, root = std::move(root)](GateAuthority&) mutable noexcept { return snapshots_.create(std::move(root)); },
                      R{snapshots::Code::closed}, R{snapshots::Code::full}, logical_shift);
  }
  [[nodiscard]] snapshots::Status snapshot_retire(snapshots::LedgerNumber id) noexcept {
    using R = snapshots::Status;
    return command<R>([this, id](GateAuthority&) noexcept { return snapshots_.retire(id); }, R{snapshots::Code::closed}, R{snapshots::Code::full},
                      logical_shift);
  }
  [[nodiscard]] snapshots::Response snapshot_apply(snapshots::LedgerNumber id, snapshots::Command request) noexcept {
    using R = snapshots::Response;
    return command<R>([this, id, request = std::move(request)](GateAuthority&) mutable noexcept { return snapshots_.apply(id, std::move(request)); },
                      R{snapshots::Code::closed}, R{snapshots::Code::full}, logical_shift);
  }
  [[nodiscard]] GateSubmission submit(GateMode mode, int notify_fd, MountNumber mount = {}) {
    if(init_ != GateCode::ok) return {init_, {}};
    if(closing()) return {GateCode::closed, {}};
    if(mode != GateMode::shared && mode != GateMode::exclusive) return {GateCode::invalid, {}};
    if(!reserve(requests_shift, capacity_)) return {closing() ? GateCode::closed : GateCode::full, {}};
    int type = 0;
    socklen_t type_len = sizeof(type);
    if(::getsockopt(notify_fd, SOL_SOCKET, SO_TYPE, &type, &type_len) != 0 || type != SOCK_STREAM) {
      return_credit(requests_shift);
      return {GateCode::invalid, {}};
    }
    int duplicate = ::fcntl(notify_fd, F_DUPFD_CLOEXEC, 0);
    if(duplicate < 0) {
      return_credit(requests_shift);
      return {GateCode::io_error, {}};
    }
#ifdef SO_NOSIGPIPE
    int no_sigpipe = 1;
    if(::setsockopt(duplicate, SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe, sizeof(no_sigpipe)) != 0) {
      ::close(duplicate);
      return_credit(requests_shift);
      return {GateCode::io_error, {}};
    }
#endif
    auto sink = std::make_unique<SocketNotice>(duplicate);
    auto ticket = next_ticket();
    if(!ticket.value) {
      return_credit(requests_shift);
      return {GateCode::unavailable, {}};
    }
    Task task{[this, ticket, mode, mount, sink = std::move(sink)]() mutable noexcept {
      auto before = authority_.size();
      auto code = authority_.request(ticket, mode, std::move(sink), mount);
      if(code != GateCode::ok && code != GateCode::invalid) {
        std::fprintf(stderr, "native execution gate reduction failed (status %d)\n", static_cast<int>(code));
        auto shutdown = authority_.shutdown();
        if(shutdown != GateCode::ok) std::fprintf(stderr, "native execution gate still holds leases (status %d)\n", static_cast<int>(shutdown));
      }
      return_credit(requests_shift, before + 1 - authority_.size());
    }};
    if(executor_->try_dispatch_batch(&task, 1) != 1) {
      return_credit(requests_shift);
      return {GateCode::full, {}};
    }
    return {GateCode::ok, ticket};
  }
  [[nodiscard]] GateCode release(GateTicketNumber ticket) noexcept { return finish(ticket, false); }
  [[nodiscard]] GateCode abandon(GateTicketNumber ticket) noexcept { return finish(ticket, true); }
  [[nodiscard]] GateSnapshot snapshot() noexcept {
    return command<GateSnapshot>([](GateAuthority& owner) noexcept { return owner.snapshot(); }, GateSnapshot{GateCode::closed}, GateSnapshot{GateCode::full},
                                 inspection_shift);
  }
  [[nodiscard]] MountReceipt prepare_mount() noexcept {
    return command<MountReceipt>([this](GateAuthority&) noexcept { return registry_.prepare(); }, {GateCode::closed, {}}, {GateCode::full, {}}, registry_shift);
  }
  [[nodiscard]] RegistryReceipt publish(RegistryUpdate update) noexcept {
    return command<RegistryReceipt>([this, update = std::move(update)](GateAuthority&) noexcept { return registry_.publish(update); }, {GateCode::closed},
                                    {GateCode::full}, registry_shift);
  }
  [[nodiscard]] RegistryReceipt registry_snapshot() noexcept {
    return command<RegistryReceipt>([this](GateAuthority&) noexcept { return registry_.snapshot(); }, {GateCode::closed}, {GateCode::full}, registry_shift);
  }
  [[nodiscard]] GateCode admit_mount(MountNumber mount) noexcept {
    return command<GateCode>([this, mount](GateAuthority&) noexcept { return registry_.admit(mount); }, GateCode::closed, GateCode::full, registry_shift);
  }
  [[nodiscard]] GateCode activate_private(MountNumber mount) noexcept {
    return command<GateCode>([this, mount](GateAuthority&) noexcept { return registry_.activate_private(mount); }, GateCode::closed, GateCode::full,
                             registry_shift);
  }
  [[nodiscard]] GateCode revoke_mount(MountNumber mount) noexcept {
    return command<GateCode>([this, mount](GateAuthority&) noexcept { return registry_.revoke(mount); }, GateCode::closed, GateCode::full, registry_shift);
  }
  [[nodiscard]] WorkerOffer prepare_worker(GateTicketNumber parent) noexcept {
    if(!worker_capacity_) return {GateCode::unavailable, {}};
    if(init_ != GateCode::ok || closing()) return {GateCode::closed, {}};
    if(!reserve(workers_shift, worker_capacity_)) return {closing() ? GateCode::closed : GateCode::full, {}};
    auto offer = command<WorkerOffer>([this, parent](GateAuthority& gate) noexcept { return workers_.prepare(gate, parent); }, {GateCode::closed, {}},
                                      {GateCode::full, {}}, completions_shift);
    if(offer.code != GateCode::ok) return_credit(workers_shift);
    return offer;
  }
  [[nodiscard]] GateCode claim_worker(WorkerNumber worker) noexcept {
    return command<GateCode>([this, worker](GateAuthority&) noexcept { return workers_.claim(worker); }, GateCode::closed, GateCode::full, completions_shift);
  }
  [[nodiscard]] GateCode cancel_worker(WorkerNumber worker) noexcept {
    return command<GateCode>([this, worker](GateAuthority&) noexcept { return workers_.cancel(worker); }, GateCode::closed, GateCode::full, completions_shift);
  }
  [[nodiscard]] WorkerSettlement settle_worker(WorkerNumber worker, WorkerObservation observation) noexcept {
    return command<WorkerSettlement>(
        [this, worker, observation](GateAuthority& gate) noexcept {
          auto receipt = workers_.settle(gate, worker, observation);
          if(receipt.code == GateCode::ok) return_credit(workers_shift);
          return receipt;
        },
        {GateCode::closed}, {GateCode::full}, completions_shift);
  }
  [[nodiscard]] GateCode close() noexcept {
    if(init_ != GateCode::ok) return init_;
    std::uint64_t expected = 0;
    if(!admission_.compare_exchange_strong(expected, stop, std::memory_order_acq_rel)) return (expected & stop) ? GateCode::closed : GateCode::busy;
    return force_stop();
  }
};
}
