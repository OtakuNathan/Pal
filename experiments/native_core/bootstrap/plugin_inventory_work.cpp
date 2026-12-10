#include "plugin_inventory_work.hpp"
#include "pal_native/static_flow.hpp"
#include <uv.h>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native plugin inventory work requires explicit outcomes
#endif
namespace pal::native_v1::bootstrap::plugin_inventory_work {
struct WorkError {
  int system;
};
}
namespace flux_foundry {
template <> struct awaitable_creating_error<pal::native_v1::bootstrap::plugin_inventory_work::WorkError> {
  static auto make() noexcept { return pal::native_v1::bootstrap::plugin_inventory_work::WorkError{UV_ENOMEM}; }
};
template <> struct async_submission_failed_error<pal::native_v1::bootstrap::plugin_inventory_work::WorkError> {
  static auto make(int code) noexcept { return pal::native_v1::bootstrap::plugin_inventory_work::WorkError{code}; }
};
template <> struct cancel_error<pal::native_v1::bootstrap::plugin_inventory_work::WorkError> {
  static auto make(cancel_kind) noexcept { return pal::native_v1::bootstrap::plugin_inventory_work::WorkError{UV_ECANCELED}; }
};
}
namespace pal::native_v1::bootstrap::plugin_inventory_work {
namespace {
struct Job {
  uv_loop_t* loop;
  std::string root;
};
class Awaitable final : public flux_foundry::fast_awaitable_base<Awaitable, InstalledRegistryObservation, WorkError> {
  std::optional<Job> job_;
  std::optional<InstalledRegistryObservation> result_;
  uv_work_t work_{};
  static void work(uv_work_t* request) noexcept {
    auto* self = static_cast<Awaitable*>(request->data);
    self->result_.emplace(observe_installed_plugin_registry(std::move(self->job_->root)));
  }
  static void joined(uv_work_t* request, int status) noexcept {
    auto* self = static_cast<Awaitable*>(request->data);
    self->job_.reset();
    if(!status && self->result_) self->resume(async_result_type(flux_foundry::value_tag, std::move(*self->result_)));
    else self->resume(async_result_type(flux_foundry::error_tag, WorkError{status ? status : UV_EIO}));
  }

public:
  using async_result_type = flux_foundry::result_t<InstalledRegistryObservation, WorkError>;
  explicit Awaitable(flux_foundry::result_t<Job, WorkError>&& input) noexcept {
    if(input.has_value()) job_.emplace(std::move(input.value()));
  }
  bool available() const noexcept { return bool(job_); }
  int submit() noexcept {
    work_.data = this;
    auto code = job_->loop ? uv_queue_work(job_->loop, &work_, work, joined) : UV_EINVAL;
    if(code) {
      job_.reset();
      resume(async_result_type(flux_foundry::error_tag, WorkError{code}));
    }
    return 0;
  }
};
struct Receiver {
  using value_type = Awaitable::async_result_type;
  Done* completion;
  void emplace(value_type&& value) noexcept {
    auto done = std::unique_ptr<Done>(completion);
    (*done)(value.has_value() ? std::move(value.value())
                              : InstalledRegistryObservation{InstalledLanguageFailure{InstalledLanguageStage::work, 0, value.error().system}});
  }
};
}
Enqueue submit(uv_loop_s& loop, std::string root, Done done) noexcept {
  if(!done || root.empty()) return Enqueue::invalid;
  static constexpr auto blueprint = flux_foundry::make_blueprint<Job, WorkError>() | ff_static::await_inline<Awaitable>() | flux_foundry::end();
  auto completion = std::unique_ptr<Done>(new(std::nothrow) Done(std::move(done)));
  if(!completion) return Enqueue::full;
  auto runner = flux_foundry::make_runner_view(blueprint, Receiver{completion.get()});
  auto* transferred = completion.release();
  if(!runner(Job{&loop, std::move(root)})) {
    delete transferred;
    return Enqueue::full;
  }
  return Enqueue::queued;
}
}
