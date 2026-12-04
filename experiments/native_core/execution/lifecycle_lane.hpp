#pragma once
#include "worker_authority.hpp"
#include "logical_state.hpp"
#include "snapshot_capture_pool.hpp"
#include "pal_native/static_flow.hpp"
#include <uv.h>
#if __has_include(<flux_foundry/executor/uv_executor.h>)
#include <flux_foundry/executor/uv_executor.h>
#else
#include <executor/uv_executor.h>
#endif
#include <atomic>
#include <cerrno>
#include <chrono>
#include <thread>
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
  // Stable lifetime through the joined FF lane. Only the owner thread
  // uses this bare authority after launch; producers submit owning values.
  RegistryAuthority registry_;
  lease::access::exclusive_access<RegistryAuthority> registry_access_{lease::access::make_rw(registry_)};
  GateAuthority authority_;
  WorkerAuthority workers_;
  logical::StorePool logical_;
  snapshots::Pool snapshots_;
  snapshots::files::CapturePool captures_;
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
    authority_.publish_refusals();
    if(exit_ != GateCode::ok) std::fprintf(stderr, "native execution gate stopped with unbalanced leases (status %d)\n", static_cast<int>(exit_));
    if(workers_.size()) {
      exit_ = GateCode::busy;
      std::fputs("native execution owner stopped with unjoined workers\n", stderr);
    }
    if(!captures_.empty()) {
      exit_ = GateCode::busy;
      std::fputs("native snapshot owner stopped with unjoined captures\n", stderr);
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
  template <class R> struct AsyncReceipt {
    std::binary_semaphore done{0};
    std::optional<R> result;
    void deliver(R value) noexcept {
      result.emplace(std::move(value));
      done.release();
    }
  };
  // All synchronous and suspended FF commands use the same admission
  // boundary. A producer may wake before semaphore release returns;
  // its handle and the completing receiver jointly own only the receipt.
  template <class R, class Start, class Refuse> [[nodiscard]] R await_command(Start start, Refuse refuse, unsigned shift, bool join = false) noexcept {
    if(init_ != GateCode::ok || closing()) return refuse(true);
    auto bound = shift == completions_shift ? capacity_ + worker_capacity_ * 2 : 16;
    while(!reserve(shift, bound)) {
      if(closing()) return refuse(true);
      if(!join) return refuse(false);
      // A physical effect already owns a lifetime credit. Retry only
      // an explicit pre-admission refusal until its exact join is admitted.
      std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    auto receipt = std::make_shared<AsyncReceipt<R>>();
    Task task{[receipt, start = std::move(start)]() mutable noexcept { start(std::move(receipt)); }};
    while(executor_->try_dispatch_batch(&task, 1) != 1) {
      if(!join || closing()) {
        return_credit(shift);
        return refuse(closing());
      }
      std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    receipt->done.acquire();
    return_credit(shift);
    return std::move(*receipt->result);
  }
  template <class R, class F> [[nodiscard]] R command(F fn, R closed, R busy, unsigned shift) noexcept {
    return await_command<R>(
        [this, fn = std::move(fn)](auto receipt) mutable noexcept { receipt->deliver(fn(authority_)); },
        [closed = std::move(closed), busy = std::move(busy)](bool stopped) mutable -> R { return stopped ? std::move(closed) : std::move(busy); }, shift);
  }
  template <class R, class F, class Refuse> [[nodiscard]] R join_command(F fn, Refuse refuse) noexcept {
    return await_command<R>([this, fn = std::move(fn)](auto receipt) mutable noexcept { receipt->deliver(fn(authority_)); }, std::move(refuse), logical_shift,
                            true);
  }
  using CaptureReply = snapshots::files::CaptureReply;
  using CaptureCode = snapshots::files::CaptureCode;
  using CaptureNumber = snapshots::files::CaptureNumber;
  using FileResult = flux_foundry::result_t<snapshots::files::Completion, snapshots::files::FlowFailure>;
  struct CaptureWork {
    CaptureCode code;
    CaptureNumber number{};
    snapshots::files::WorkNumber ticket{};
    std::optional<FileResult> result{};
  };
  struct FileReceiver {
    using value_type = FileResult;
    std::shared_ptr<AsyncReceipt<CaptureWork>> receipt;
    CaptureNumber number;
    snapshots::files::WorkNumber ticket;
    void emplace(FileResult&& result) noexcept { receipt->deliver({CaptureCode::ok, number, ticket, std::move(result)}); }
  };
  void start_capture_work(snapshots::files::WorkPlan plan, std::shared_ptr<AsyncReceipt<CaptureWork>> receipt) noexcept {
    using namespace snapshots::files;
    if(plan.code != CaptureCode::ok || !plan.operation) {
      receipt->deliver({plan.code == CaptureCode::ok ? CaptureCode::invariant : plan.code, plan.number});
      return;
    }
    start_file_operation(std::move(*plan.operation), FileReceiver{std::move(receipt), plan.number, plan.ticket});
  }
  template <class Receiver> void start_file_operation(snapshots::files::Operation operation, Receiver receiver) noexcept {
    using namespace snapshots::files;
    // The immutable blueprint has resident image lifetime; every physical
    // FF receipt joins before that owner can be torn down. Borrow its view
    // without allocating or reference-counting a blueprint control block.
    static constexpr auto blueprint = flux_foundry::make_blueprint<Job, FlowFailure>() | ff_static::await_inline<FileAwaitable>() | flux_foundry::end();
    auto runner = flux_foundry::make_runner_view(blueprint, receiver);
    // This static blueprint is always present. FF declines to start only if
    // controller allocation fails, before any file effect or receiver call.
    if(!runner(Job{&loop_, std::move(operation)})) receiver.emplace(flux_foundry::error_t<FlowFailure>{FlowFailure{FlowFailure::Kind::allocation}});
  }
  [[nodiscard]] CaptureReply join_capture_work(CaptureWork work) noexcept {
    using namespace snapshots::files;
    if(!work.result) return {work.code, work.number, work.number.value && work.code != CaptureCode::stale && work.code != CaptureCode::closed};
    auto number = work.number;
    // Move all completed values through a second FF command. The capture
    // lifetime credit is still held, so even a saturated lane must join
    // this exact receipt before close or another operation can proceed.
    auto joined = join_command<Joined>(
        [this, work = std::move(work)](GateAuthority&) mutable noexcept {
          auto result = captures_.settle(work.number, work.ticket, std::move(*work.result));
          if(result.publish) {
            auto ref = std::move(*result.publish);
            auto published = snapshots_.apply(result.ledger, snapshots::PublishCapture{{std::move(result.pending), {ref}}});
            if(published.code == snapshots::Code::ok && std::get_if<bool>(&published.value) && *std::get_if<bool>(&published.value))
              result.reply.reference = std::move(ref);
            else {
              result.reply.code = CaptureCode::publication_refused;
              result.reply.publication = published.code;
              // Physical publish succeeded but ownership did not. Preserve
              // the orphan for the fenced recovery sweep; never lie about it.
            }
            result.publish.reset();
          }
          return result;
        },
        [number](bool stopped) { return Joined{{stopped ? CaptureCode::closed : CaptureCode::full, number}}; });
    if(joined.release_lifetime) return_credit(logical_shift);
    return std::move(joined.reply);
  }
  using ReapReply = snapshots::files::ReapReply;
  using ReapCode = snapshots::files::ReapCode;
  struct ReapWork {
    ReapReply reply;
    snapshots::LedgerNumber ledger{};
    std::vector<snapshots::files::RemovalTicket> expected{};
    std::optional<FileResult> result{};
  };
  struct ReapReceiver {
    using value_type = FileResult;
    std::shared_ptr<AsyncReceipt<ReapWork>> receipt;
    void emplace(FileResult&& result) noexcept {
      // The owner prepared the immutable ticket values in this receipt
      // before submitting. The FF receiver copies only its noexcept handle.
      receipt->result->result.emplace(std::move(result));
      receipt->done.release();
    }
  };
  void start_reap_work(snapshots::LedgerNumber id, std::shared_ptr<AsyncReceipt<ReapWork>> receipt) noexcept {
    using namespace snapshots::files;
    auto root = snapshots_.location(id);
    if(root.code != snapshots::Code::ok) {
      receipt->deliver({{ReapCode::ledger_refused, root.code}});
      return;
    }
    auto claims = snapshots_.apply(id, snapshots::ClaimReap{});
    if(claims.code != snapshots::Code::ok) {
      receipt->deliver({{ReapCode::ledger_refused, claims.code}});
      return;
    }
    auto* batch = std::get_if<std::vector<snapshots::Claim>>(&claims.value);
    if(!batch) {
      auto disabled = snapshots_.apply(id, snapshots::Disable{});
      receipt->deliver({{ReapCode::invariant, disabled.code}});
      return;
    }
    if(batch->empty()) {
      receipt->deliver({{ReapCode::ok}});
      return;
    }
    std::vector<RemovalTicket> expected;
    expected.reserve(batch->size());
    for(auto const& claim : *batch) expected.push_back({claim.ticket, claim.ref.id});
    receipt->result.emplace(ReapWork{ReapReply{ReapCode::ok}, id, std::move(expected)});
    start_file_operation(RemoveBatch{std::move(root.value), std::move(*batch)}, ReapReceiver{std::move(receipt)});
  }
  [[nodiscard]] ReapReply join_reap_work(ReapWork work) noexcept {
    using namespace snapshots::files;
    if(!work.result) return std::move(work.reply);
    return join_command<ReapReply>(
        [this, work = std::move(work)](GateAuthority&) mutable noexcept {
          ReapReply reply{ReapCode::ok};
          if(!work.result->has_value()) {
            // FF creation/admission failures occurred before any file effect.
            auto failure = work.result->error();
            reply.code = ReapCode::flow_failure;
            reply.flow_failure = failure.kind;
            reply.backend_status = failure.detail;
            for(auto ticket : work.expected) reply.removals.push_back({std::move(ticket)});
          } else {
            auto result = std::move(work.result->value());
            reply.extent = result.extent;
            reply.backend_status = result.backend_status;
            reply.removals = std::move(result.removals);
            if(result.extent == WorkExtent::not_submitted) reply.code = ReapCode::submission_refused;
            else if(result.extent == WorkExtent::cancelled) reply.code = ReapCode::cancelled;
            else if(result.backend_status || !result.failure.ok()) reply.code = ReapCode::invariant;
          }
          if(reply.removals.size() != work.expected.size() ||
             !std::equal(reply.removals.begin(), reply.removals.end(), work.expected.begin(),
                         [](RemovalResult const& result, RemovalTicket const& expected) { return result.ticket == expected; })) {
            // An unknown physical effect cannot authorize either resurrection
            // or retirement. Preserve the outstanding ticket and disable claims.
            auto disabled = snapshots_.apply(work.ledger, snapshots::Disable{});
            reply.code = ReapCode::invariant;
            reply.authority = disabled.code;
            return reply;
          }
          for(auto const& removal : reply.removals) {
            auto settled =
                snapshots_.apply(work.ledger, snapshots::Settle{{removal.ticket.ticket, removal.ticket.id, removal.attempted && removal.failure.ok()}});
            if(settled.code != snapshots::Code::ok) {
              reply.code = ReapCode::ledger_refused;
              reply.authority = settled.code;
            }
          }
          return reply;
        },
        [](bool stopped) { return ReapReply{stopped ? ReapCode::closed : ReapCode::full}; });
  }
  using SweepReply = snapshots::files::SweepReply;
  struct SweepWork {
    SweepReply reply;
    snapshots::LedgerNumber ledger{};
    snapshots::SweepNumber ticket{};
    std::optional<FileResult> result{};
  };
  struct SweepReceiver {
    using value_type = FileResult;
    std::shared_ptr<AsyncReceipt<SweepWork>> receipt;
    snapshots::LedgerNumber ledger;
    snapshots::SweepNumber ticket;
    void emplace(FileResult&& result) noexcept { receipt->deliver({SweepReply{ReapCode::ok}, ledger, ticket, std::move(result)}); }
  };
  void start_sweep_work(snapshots::LedgerNumber id, std::shared_ptr<AsyncReceipt<SweepWork>> receipt) noexcept {
    using namespace snapshots::files;
    if(captures_.has_ledger(id)) {
      receipt->deliver({{ReapCode::ledger_refused, snapshots::Code::busy}});
      return;
    }
    auto begun = snapshots_.begin_sweep(id);
    if(begun.code != snapshots::Code::ok) {
      receipt->deliver({{ReapCode::ledger_refused, begun.code}});
      return;
    }
    if(!begun.value) {
      receipt->deliver({{ReapCode::ok}});
      return;
    }
    auto plan = std::move(*begun.value);
    start_file_operation(SweepJob{std::move(plan.root), std::move(plan.retained)}, SweepReceiver{std::move(receipt), id, plan.number});
  }
  [[nodiscard]] SweepReply join_sweep_work(SweepWork work) noexcept {
    using namespace snapshots::files;
    if(!work.result) return std::move(work.reply);
    return join_command<SweepReply>(
        [this, work = std::move(work)](GateAuthority&) mutable noexcept {
          SweepReply reply{ReapCode::ok};
          if(!work.result->has_value()) {
            auto failure = work.result->error();
            reply.code = ReapCode::flow_failure;
            reply.flow_failure = failure.kind;
            reply.backend_status = failure.detail;
          } else {
            auto result = std::move(work.result->value());
            reply.extent = result.extent;
            reply.backend_status = result.backend_status;
            if(result.extent == WorkExtent::not_submitted) reply.code = ReapCode::submission_refused;
            else if(result.extent == WorkExtent::cancelled) reply.code = ReapCode::cancelled;
            else if(!result.sweep || result.backend_status) {
              reply.code = ReapCode::invariant;
              auto disabled = snapshots_.apply(work.ledger, snapshots::Disable{});
              reply.authority = disabled.code;
            } else {
              reply.evidence = std::move(*result.sweep);
              if(!reply.evidence.failure.ok()) reply.code = ReapCode::file_failure;
            }
          }
          auto settled = snapshots_.finish_sweep(work.ledger, work.ticket);
          if(settled.code != snapshots::Code::ok) {
            reply.code = ReapCode::ledger_refused;
            reply.authority = settled.code;
          }
          return reply;
        },
        [](bool stopped) { return SweepReply{stopped ? ReapCode::closed : ReapCode::full}; });
  }
  using PreviewReply = snapshots::files::PreviewReply;
  struct PreviewWork {
    PreviewReply reply;
    snapshots::LedgerNumber ledger{};
    std::optional<snapshots::OwnerKey> loan{};
    std::optional<FileResult> result{};
  };
  struct PreviewReceiver {
    using value_type = FileResult;
    std::shared_ptr<AsyncReceipt<PreviewWork>> receipt;
    void emplace(FileResult&& result) noexcept {
      receipt->result->result.emplace(std::move(result));
      receipt->done.release();
    }
  };
  void start_preview_work(snapshots::LedgerNumber id, snapshots::files::PreviewRequest request, std::shared_ptr<AsyncReceipt<PreviewWork>> receipt) noexcept {
    using namespace snapshots::files;
    auto pinned = snapshots_.preview_pin(id, std::move(request.ref));
    if(pinned.code != snapshots::Code::ok) {
      receipt->deliver({{ReapCode::ledger_refused, pinned.code}});
      return;
    }
    auto access = std::move(pinned.value);
    receipt->result.emplace(PreviewWork{PreviewReply{ReapCode::ok}, id, std::move(access.loan)});
    start_file_operation(PreviewJob{std::move(access.root), std::move(access.ref), request.budget}, PreviewReceiver{std::move(receipt)});
  }
  [[nodiscard]] PreviewReply join_preview_work(PreviewWork work) noexcept {
    using namespace snapshots::files;
    if(!work.result) return std::move(work.reply);
    return join_command<PreviewReply>(
        [this, work = std::move(work)](GateAuthority&) mutable noexcept {
          PreviewReply reply{ReapCode::ok};
          if(!work.result->has_value()) {
            auto failure = work.result->error();
            reply.code = ReapCode::flow_failure;
            reply.flow_failure = failure.kind;
            reply.backend_status = failure.detail;
          } else {
            auto result = std::move(work.result->value());
            reply.extent = result.extent;
            reply.backend_status = result.backend_status;
            reply.failure = result.failure;
            if(result.extent == WorkExtent::not_submitted) reply.code = ReapCode::submission_refused;
            else if(result.extent == WorkExtent::cancelled) reply.code = ReapCode::cancelled;
            else if(!result.failure.ok()) reply.code = ReapCode::file_failure;
            else if(!result.preview || result.backend_status) reply.code = ReapCode::invariant;
            else reply.value = std::move(result.preview);
          }
          if(!work.loan) {
            reply.code = ReapCode::invariant;
            return reply;
          }
          // No read lease crosses the suspension. The temporary *file owner*
          // stays installed until the physical read has actually joined.
          auto released = snapshots_.preview_release(work.ledger, std::move(*work.loan));
          if(released.code != snapshots::Code::ok) {
            reply.code = ReapCode::ledger_refused;
            reply.authority = released.code;
          } else reply.needs_reap = released.value;
          return reply;
        },
        [](bool stopped) { return PreviewReply{stopped ? ReapCode::closed : ReapCode::full}; });
  }
  [[nodiscard]] GateCode finish(GateTicketNumber ticket, bool abandon) noexcept {
    return command<GateCode>(
        [this, ticket, abandon](GateAuthority& owner) noexcept {
          auto before = owner.size();
          auto code = abandon ? owner.abandon(registry_access_.borrow_ro(), ticket) : owner.release(registry_access_.borrow_ro(), ticket);
          auto after = owner.size();
          return_credit(requests_shift, before - after);
          owner.publish_refusals();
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
    return command<R>(
        [this, id](GateAuthority&) noexcept {
          if(captures_.has_ledger(id)) return R{snapshots::Code::busy};
          return snapshots_.retire(id);
        },
        R{snapshots::Code::closed}, R{snapshots::Code::full}, logical_shift);
  }
  [[nodiscard]] CaptureReply snapshot_capture_begin(snapshots::LedgerNumber ledger, snapshots::files::CaptureRequest request) noexcept {
    if(init_ != GateCode::ok || closing()) return {CaptureCode::closed};
    // At most eight persistent capture credits; the remaining logical
    // command credits allow those captures to append, finish and abort.
    if(!reserve(logical_shift, 8)) return {closing() ? CaptureCode::closed : CaptureCode::full};
    auto work = await_command<CaptureWork>(
        [this, ledger, request = std::move(request)](auto receipt) mutable noexcept {
          auto root = snapshots_.capture_location(ledger);
          if(root.code != snapshots::Code::ok) {
            receipt->deliver({root.code == snapshots::Code::busy ? CaptureCode::busy : CaptureCode::closed});
            return;
          }
          start_capture_work(captures_.begin(ledger, std::move(root.value), std::move(request)), std::move(receipt));
        },
        [](bool stopped) { return CaptureWork{stopped ? CaptureCode::closed : CaptureCode::full}; }, logical_shift);
    if(!work.result) return_credit(logical_shift);
    return join_capture_work(std::move(work));
  }
  [[nodiscard]] CaptureReply snapshot_capture_apply(CaptureNumber number, snapshots::files::CaptureCommand command_value) noexcept {
    auto work = await_command<CaptureWork>(
        [this, number, command_value = std::move(command_value)](auto receipt) mutable noexcept {
          start_capture_work(captures_.take(number, std::move(command_value)), std::move(receipt));
        },
        [number](bool stopped) { return CaptureWork{stopped ? CaptureCode::closed : CaptureCode::full, number}; }, logical_shift);
    return join_capture_work(std::move(work));
  }
  [[nodiscard]] ReapReply snapshot_reap(snapshots::LedgerNumber ledger) noexcept {
    if(init_ != GateCode::ok || closing()) return {ReapCode::closed};
    // Retain one maintenance credit across physical effects and exact
    // settlement. Capture credits alone are bounded to eight.
    if(!reserve(logical_shift, 12)) return {closing() ? ReapCode::closed : ReapCode::full};
    auto work = await_command<ReapWork>([this, ledger](auto receipt) mutable noexcept { start_reap_work(ledger, std::move(receipt)); },
                                        [](bool stopped) { return ReapWork{{stopped ? ReapCode::closed : ReapCode::full}}; }, logical_shift);
    auto result = join_reap_work(std::move(work));
    return_credit(logical_shift);
    return result;
  }
  [[nodiscard]] SweepReply snapshot_sweep(snapshots::LedgerNumber ledger) noexcept {
    if(init_ != GateCode::ok || closing()) return {ReapCode::closed};
    if(!reserve(logical_shift, 12)) return {closing() ? ReapCode::closed : ReapCode::full};
    auto work = await_command<SweepWork>([this, ledger](auto receipt) mutable noexcept { start_sweep_work(ledger, std::move(receipt)); },
                                         [](bool stopped) { return SweepWork{{stopped ? ReapCode::closed : ReapCode::full}}; }, logical_shift);
    auto result = join_sweep_work(std::move(work));
    return_credit(logical_shift);
    return result;
  }
  [[nodiscard]] PreviewReply snapshot_preview(snapshots::LedgerNumber ledger, snapshots::files::PreviewRequest request) noexcept {
    if(init_ != GateCode::ok || closing()) return {ReapCode::closed};
    if(!reserve(logical_shift, 12)) return {closing() ? ReapCode::closed : ReapCode::full};
    auto work = await_command<PreviewWork>(
        [this, ledger, request = std::move(request)](auto receipt) mutable noexcept { start_preview_work(ledger, std::move(request), std::move(receipt)); },
        [](bool stopped) { return PreviewWork{{stopped ? ReapCode::closed : ReapCode::full}}; }, logical_shift);
    auto result = join_preview_work(std::move(work));
    return_credit(logical_shift);
    return result;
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
      auto code = authority_.request(registry_access_.borrow_ro(), ticket, mode, std::move(sink), mount);
      if(code != GateCode::ok && code != GateCode::invalid) {
        std::fprintf(stderr, "native execution gate reduction failed (status %d)\n", static_cast<int>(code));
        auto shutdown = authority_.shutdown();
        if(shutdown != GateCode::ok) std::fprintf(stderr, "native execution gate still holds leases (status %d)\n", static_cast<int>(shutdown));
      }
      return_credit(requests_shift, before + 1 - authority_.size());
      authority_.publish_refusals();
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
    return command<MountReceipt>([this](GateAuthority&) noexcept { return registry_access_->prepare(); }, {GateCode::closed, {}}, {GateCode::full, {}},
                                 registry_shift);
  }
  [[nodiscard]] RegistryReceipt publish(RegistryUpdate update) noexcept {
    return command<RegistryReceipt>([this, update = std::move(update)](GateAuthority&) noexcept { return registry_access_->publish(update); },
                                    {GateCode::closed}, {GateCode::full}, registry_shift);
  }
  [[nodiscard]] RegistryReceipt registry_snapshot() noexcept {
    return command<RegistryReceipt>([this](GateAuthority&) noexcept { return registry_access_.borrow_ro()->snapshot(); }, {GateCode::closed}, {GateCode::full},
                                    registry_shift);
  }
  [[nodiscard]] GateCode admit_mount(MountNumber mount) noexcept {
    return command<GateCode>([this, mount](GateAuthority&) noexcept { return registry_access_.borrow_ro()->admit(mount); }, GateCode::closed, GateCode::full,
                             registry_shift);
  }
  [[nodiscard]] GateCode activate_private(MountNumber mount) noexcept {
    return command<GateCode>([this, mount](GateAuthority&) noexcept { return registry_access_->activate_private(mount); }, GateCode::closed, GateCode::full,
                             registry_shift);
  }
  [[nodiscard]] GateCode revoke_mount(MountNumber mount) noexcept {
    return command<GateCode>([this, mount](GateAuthority&) noexcept { return registry_access_->revoke(mount); }, GateCode::closed, GateCode::full,
                             registry_shift);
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
