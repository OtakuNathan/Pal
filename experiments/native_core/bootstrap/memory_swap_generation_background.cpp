#include "memory_swap_generation_background.hpp"
#include <uv.h>
#define SM_DEF "memory_swap_generation_background_phase.inc"
#include <jacquard/machine.hpp>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native generation background requires explicit outcomes
#endif
namespace pal::native_v1::bootstrap::swap_work {
namespace g = memory::swap_generation;
namespace l3 = memory::l3_inventory;
l3::Outcome generation_copy_outcome(Receipt receipt) {
  if(!receipt.work_error && receipt.generation && receipt.generation->stage == g::Stage::prepared && receipt.status) return std::move(*receipt.status);
  auto result = receipt.generation ? std::move(*receipt.generation) : g::Result{};
  return l3::SwapWorkerFault{result.diagnostic.empty() ? "Native memory migration copy unavailable" : std::move(result.diagnostic),
                             static_cast<int>(result.stage),
                             result.storage.system,
                             result.storage.sqlite,
                             result.storage.cleanup,
                             static_cast<int>(result.storage.extent),
                             result.physical ? static_cast<int>(result.physical->code) : 0,
                             result.creation ? static_cast<int>(result.creation->extent) : 0,
                             receipt.work_error};
}
struct GenerationBackground::Impl {
  struct Phase final : jacquard::MemorySwapGenerationBackgroundPhase::Machine<Phase> {
    struct Rules {
      template <State F, Event E, State T> constexpr bool operator()(trans_t<F, E, T>, Phase&) const noexcept { return true; }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
  };
  static_assert(Phase::validate_rulebook());
  using S = Phase::State;
  using E = Phase::Event;
  Phase phase;
  uv_loop_s* loop;
  std::string root, id;
  Claim claim;
  Release release;
  Ready ready;
  Mount mount;
  Final final;
  Idle idle;
  Fatal fatal;
  CopyDone copy;
  Done pause_reply;
  std::optional<g::Prepared> prepared;
  std::optional<g::Result> completed;
  std::optional<ControlLease> hold;
  uv_timer_t* timer = nullptr;
  bool stopping = false, mounted = false, released = false, final_work_lost = false, pausing = false;
  Impl(uv_loop_s& l, std::string r, Claim c, Release re, Ready rd, Mount m, Final f, Idle i, Fatal ft)
      : loop(&l), root(std::move(r)), claim(std::move(c)), release(std::move(re)), ready(std::move(rd)), mount(std::move(m)), final(std::move(f)),
        idle(std::move(i)), fatal(std::move(ft)) {
    timer = new(std::nothrow) uv_timer_t{};
    if(timer && uv_timer_init(loop, timer)) {
      delete timer;
      timer = nullptr;
    }
    if(timer) timer->data = this;
  }
  template <E event> void move() noexcept {
    if(!phase.dispatch<event>()) std::terminate();
  }
  bool busy() const noexcept { return phase.state() != S::Idle; }
  void arm() noexcept {
    if(!timer || uv_is_closing(reinterpret_cast<uv_handle_t*>(timer))) std::terminate();
    if(uv_timer_start(timer, [](uv_timer_t* h) { static_cast<Impl*>(h->data)->tick(); }, 10, 0)) std::terminate();
  }
  void close_timer() noexcept {
    if(!timer) return;
    auto* owned = std::exchange(timer, nullptr);
    uv_timer_stop(owned);
    uv_close(reinterpret_cast<uv_handle_t*>(owned), [](uv_handle_t* h) { delete reinterpret_cast<uv_timer_t*>(h); });
  }
  void terminal(bool notify = true) noexcept {
    if(timer) uv_timer_stop(timer);
    move<E::Done>();
    auto key = std::exchange(id, {});
    auto result = std::exchange(completed, {});
    prepared.reset();
    hold.reset();
    auto bound = std::exchange(mounted, false);
    auto joined = std::exchange(released, false);
    auto lost = std::exchange(final_work_lost, false);
    auto skip = std::exchange(pausing, false) || stopping;
    if(notify && final) final(std::move(key), std::move(result), bound && !lost, joined && !lost, skip);
    if(stopping) close_timer();
    if(idle) idle();
  }
  void dispatch(Command command) noexcept {
    auto accepted = submit(*loop, std::move(command), [this](Receipt r) { joined(std::move(r)); });
    if(accepted != Enqueue::queued) joined({{}, {}, UV_ENOMEM});
  }
  void pause_work() noexcept {
    prepared.reset();
    move<E::Pause>();
    dispatch(Pause{root, id});
  }
  void notice(bool delivered) noexcept {
    if(phase.state() != S::Notice) return;
    if(stopping || !delivered) return terminal(false);
    move<E::Notified>();
    arm();
  }
  void claim_done(ControlClaimReceipt receipt) noexcept {
    if(phase.state() != S::Claiming) std::terminate();
    if(auto* value = std::get_if<ControlClaimed>(&receipt)) {
      hold = value->owner;
      if(stopping || pause_reply) {
        prepared.reset();
        move<E::Join>();
        return release_hold();
      }
      move<E::Claimed>();
      auto work = std::move(*prepared);
      prepared.reset();
      return dispatch(FinishGeneration{std::move(work), true});
    }
    move<E::Retry>();
    if(pause_reply) return pause_work();
    if(stopping || std::get<ControlRefused>(receipt).reason == ControlUnavailable::closing) return terminal(false);
    arm();
  }
  void release_hold() noexcept {
    if(!hold) std::terminate();
    auto accepted = release(*hold, ReceiptSink<ControlReleaseDisposition>([this](ControlReleaseDisposition disposition) noexcept {
      if(phase.state() != S::Releasing) std::terminate();
      released = disposition == ControlReleaseDisposition::released;
      hold.reset();
      if(pause_reply && released) return pause_work();
      if(pause_reply) {
        auto done = std::exchange(pause_reply, {});
        done({{}, {}, UV_EIO});
      }
      terminal();
    }));
    if(accepted == Enqueue::full) arm();
    else if(accepted != Enqueue::queued) {
      if(fatal) fatal();
      hold.reset();
      if(pause_reply) {
        auto done = std::exchange(pause_reply, {});
        done({{}, {}, UV_EIO});
      }
      terminal();
    }
  }
  void tick() noexcept {
    if(phase.state() == S::Releasing) return release_hold();
    if(phase.state() != S::Waiting) return;
    if(stopping) return terminal(false);
    if(pause_reply) return pause_work();
    if(!ready()) return arm();
    move<E::Claim>();
    auto accepted = claim(ReceiptSink<ControlClaimReceipt>([this](ControlClaimReceipt value) noexcept { claim_done(std::move(value)); }));
    if(accepted != Enqueue::queued) {
      move<E::Retry>();
      arm();
    }
  }
  void joined(Receipt receipt) noexcept {
    switch(phase.state()) {
    case S::Copying: {
      auto done = std::exchange(copy, {});
      if(receipt.work_error || !receipt.generation || !receipt.generation->next || receipt.generation->stage != g::Stage::prepared || stopping) {
        if(done) done(std::move(receipt), {});
        return terminal(false);
      }
      prepared = std::exchange(receipt.generation->next, {});
      id = prepared->id;
      move<E::Copied>();
      if(done) done(std::move(receipt), [this](bool ok) { notice(ok); });
      else notice(false);
      return;
    }
    case S::Finalizing: {
      if(receipt.generation) completed = std::move(receipt.generation);
      if(receipt.work_error || !completed) {
        final_work_lost = true;
        if(!completed) {
          completed.emplace();
          completed->stage = g::Stage::publication;
          completed->diagnostic = "Native final work receipt unavailable";
        }
      }
      if(completed && completed->stage == g::Stage::published) mounted = mount(*completed);
      bool uncertain_fence = false;
      if(completed && completed->fence && completed->fence->stage != memory::active_fence::Stage::complete) {
        auto const& f = *completed->fence;
        using Extent = memory::active_fence::Extent;
        uncertain_fence = f.held || f.catalogue != Extent::not_applied || (f.guard != Extent::not_applied && f.restored != Extent::committed);
      }
      if(final_work_lost || uncertain_fence ||
         (completed && ((completed->publication && completed->publication->settlement.extent != memory::swap::Extent::not_applied && !mounted) ||
                        (completed->release && completed->release->stage != memory::active_fence::Stage::complete)))) {
        if(fatal) fatal();
      }
      move<E::Join>();
      return release_hold();
    }
    case S::Pausing: {
      auto done = std::exchange(pause_reply, {});
      // A joined final publication may still need its mount failure
      // diagnosed; pausing never masks that receipt.
      terminal();
      if(done) done(std::move(receipt));
      return;
    }
    default:
      std::terminate();
    }
  }
};
GenerationBackground::GenerationBackground(uv_loop_s& l, std::string root, Claim c, Release r, Ready rd, Mount m, Final f, Idle i, Fatal ft)
    : impl_(new Impl(l, std::move(root), std::move(c), std::move(r), std::move(rd), std::move(m), std::move(f), std::move(i), std::move(ft))) {}
GenerationBackground::~GenerationBackground() {
  if(impl_->busy() || impl_->timer) std::terminate();
}
bool GenerationBackground::valid() const noexcept { return impl_->timer && impl_->claim && impl_->release && impl_->ready && impl_->mount; }
bool GenerationBackground::busy() const noexcept { return impl_->busy(); }
bool GenerationBackground::running(std::string_view id) const noexcept { return impl_->busy() && impl_->id == id; }
Enqueue GenerationBackground::start(Command command, std::string id, CopyDone done) noexcept {
  if(!valid() || impl_->stopping) return Enqueue::closed;
  if(impl_->busy()) return Enqueue::full;
  if(!done || (!std::holds_alternative<PrepareGeneration>(command) && !std::holds_alternative<CreateGeneration>(command))) return Enqueue::invalid;
  impl_->id = std::move(id);
  impl_->copy = std::move(done);
  impl_->move<Impl::E::Begin>();
  impl_->dispatch(std::move(command));
  return Enqueue::queued;
}
Enqueue GenerationBackground::pause(std::string id, Done done) noexcept {
  if(impl_->stopping || !impl_->busy() || id != impl_->id || impl_->pause_reply || !done) return Enqueue::full;
  auto phase = impl_->phase.state();
  if(phase == Impl::S::Copying || phase == Impl::S::Pausing) return Enqueue::full;
  impl_->pause_reply = std::move(done);
  impl_->pausing = true;
  if(phase == Impl::S::Notice || phase == Impl::S::Waiting) impl_->pause_work();
  return Enqueue::queued;
}
void GenerationBackground::stop() noexcept {
  impl_->stopping = true;
  auto phase = impl_->phase.state();
  if(phase == Impl::S::Idle) impl_->close_timer();
  else if(phase == Impl::S::Notice || phase == Impl::S::Waiting) impl_->terminal(false);
}
}
