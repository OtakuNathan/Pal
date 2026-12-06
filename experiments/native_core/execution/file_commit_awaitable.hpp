#pragma once
#include "file_commit.hpp"
#include "logical_state.hpp"
#if __has_include(<flux_foundry/flow/flow.h>)
#include <flux_foundry/flow/flow.h>
#else
#include <flow/flow.h>
#endif
namespace pal::native_v1::execution::file_commit {
struct FlowFailure {};
struct Job {
  uv_loop_t* loop;
  std::unique_ptr<State> owner;
  lease::access::exclusive_access<State> access;
  Job(uv_loop_t* lane, Request request) : loop(lane), owner(std::make_unique<State>(std::move(request))), access(lease::access::make_rw(*owner)) {}
  Job(Job&&) noexcept = default;
  Job(Job const&) = delete;
};
using Completion = flux_foundry::result_t<Job, FlowFailure>;
// The FF frame owns the job and its sole write authority. libuv's work
// handoff gives the physical backend exclusive access until its callback
// returns. The owner touches no mutable job data during that interval.
class Awaitable final : public flux_foundry::awaitable_base<Awaitable, Job, FlowFailure> {
  Job job_;
  uv_work_t work_{};
  static void work(uv_work_t* request) noexcept {
    auto* self = static_cast<Awaitable*>(request->data);
    self->job_.access.write([](State& state) noexcept {
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
      try {
#endif
        perform(state);
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
      } catch(...) {
        error(state, Stage::allocation, UV_ENOMEM);
        if(state.phase.state() != Phase::State::Ready) require(state.phase.dispatch<Phase::Event::Fail>());
      }
#endif
    });
  }
  static void joined(uv_work_t* request, int status) noexcept {
    auto* self = static_cast<Awaitable*>(request->data);
    self->job_.access.write([status](State& state) noexcept {
      if(state.phase.state() == Phase::State::Queued) {
        error(state, Stage::backend, status ? status : UV_ECANCELED);
        require(state.phase.dispatch<Phase::Event::Fail>());
      } else if(status) error(state, Stage::backend, status);
      require(state.phase.state() == Phase::State::Ready);
      require(state.phase.dispatch<Phase::Event::Join>());
    });
    self->resume(Completion(flux_foundry::value_tag, std::move(self->job_)));
    self->release();
  }

public:
  using async_result_type = Completion;
  static constexpr bool support_cancel = false;
  explicit Awaitable(Completion&& input) noexcept : job_(std::move(input).value()) {}
  bool available() const noexcept { return true; }
  void cancel() noexcept { std::terminate(); }
  int submit() noexcept {
    retain();
    job_.access.write([](State& state) noexcept { require(state.phase.dispatch<Phase::Event::Queue>()); });
    work_.data = this;
    const auto code = job_.loop ? uv_queue_work(job_.loop, &work_, work, joined) : UV_EINVAL;
    if(code) {
      job_.access.write([code](State& state) noexcept {
        error(state, Stage::submission, code);
        require(state.phase.dispatch<Phase::Event::Fail>());
        require(state.phase.dispatch<Phase::Event::Join>());
      });
      resume(Completion(flux_foundry::value_tag, std::move(job_)));
      release();
    }
    return 0;
  }
};
inline constinit flux_foundry::flow_impl::inline_executor inline_resume{};
inline constexpr auto blueprint() noexcept {
  return flux_foundry::make_blueprint<Job, FlowFailure>() | flux_foundry::via(&inline_resume) | flux_foundry::await<Awaitable>(&inline_resume) |
         flux_foundry::end();
}
template <class Receiver> void start(uv_loop_t* loop, Request request, Receiver receiver) noexcept {
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
  try {
#endif
    Job job(loop, std::move(request));
    static constexpr auto plan = blueprint();
    auto runner = flux_foundry::make_runner_view(plan, receiver);
    if(!runner(std::move(job))) receiver.emplace(flux_foundry::error_t<FlowFailure>{FlowFailure{}});
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
  } catch(...) { receiver.emplace(flux_foundry::error_t<FlowFailure>{FlowFailure{}}); }
#endif
}
inline Result consume(Job job) noexcept {
  return job.access.borrow_ro().read([](State const& state) noexcept {
    require(state.phase.state() == Phase::State::Joined);
    return state.result;
  });
}
template <class Sink> struct Receiver {
  using value_type = Completion;
  Sink sink;
  void emplace(Completion&& input) noexcept {
    using R = logical::Receipt<Result>;
    if(input.has_error()) sink(R{logical::Code::allocation_failed});
    else sink(R{logical::Code::ok, consume(std::move(input).value())});
  }
};
}
namespace flux_foundry {
template <> struct awaitable_creating_error<pal::native_v1::execution::file_commit::FlowFailure> {
  static pal::native_v1::execution::file_commit::FlowFailure make() noexcept { return {}; }
};
template <> struct async_submission_failed_error<pal::native_v1::execution::file_commit::FlowFailure> {
  static pal::native_v1::execution::file_commit::FlowFailure make(int) noexcept { return {}; }
};
template <> struct cancel_error<pal::native_v1::execution::file_commit::FlowFailure> {
  static pal::native_v1::execution::file_commit::FlowFailure make(cancel_kind) noexcept { return {}; }
};
}
