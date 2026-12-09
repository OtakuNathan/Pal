#include "memory_review_control.hpp"
#include "../history/review_coordinator.hpp"
#include "../history/review_presentation.hpp"
#include "pal_native/static_flow.hpp"
#include <filesystem>
#include <uv.h>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native memory review control requires explicit outcomes
#endif

namespace pal::native_v1::bootstrap {
struct ReviewOpenError {
  int system;
};
}
namespace flux_foundry {
template <> struct awaitable_creating_error<pal::native_v1::bootstrap::ReviewOpenError> {
  static auto make() noexcept { return pal::native_v1::bootstrap::ReviewOpenError{UV_ENOMEM}; }
};
template <> struct async_submission_failed_error<pal::native_v1::bootstrap::ReviewOpenError> {
  static auto make(int status) noexcept { return pal::native_v1::bootstrap::ReviewOpenError{status}; }
};
template <> struct cancel_error<pal::native_v1::bootstrap::ReviewOpenError> {
  static auto make(cancel_kind) noexcept { return pal::native_v1::bootstrap::ReviewOpenError{UV_ECANCELED}; }
};
}
namespace pal::native_v1::bootstrap {
namespace {
namespace r = memory::review;
namespace c = memory::review_coordinator;
namespace s = memory::review_state;
using Json = ir::Json;
enum class OpenCode { ok, unavailable, refused, storage, malformed };
struct OpenResult {
  OpenCode code;
  std::string text;
};
struct OpenJob {
  uv_loop_t* loop;
  std::string root, batch, timestamp;
  channel::UserRoute route;
};
OpenResult absent(std::string batch) { return {OpenCode::ok, batch.empty() ? "No pending memory proposals." : "Memory review batch not found."}; }
bool absent_path(std::filesystem::file_status status, std::error_code error) noexcept {
  return status.type() == std::filesystem::file_type::not_found && (!error || error == std::errc::no_such_file_or_directory);
}
OpenResult open_review(OpenJob job) {
  auto parsed = ir::parse_json(job.route.reply_target);
  auto* target = std::get_if<Json>(&parsed);
  if(!target || !target->is_object() || job.route.endpoint.empty() || job.route.scope.empty()) return {OpenCode::refused, "Native review route unavailable."};
  // A private native socket is scoped to its runtime owner. External
  // conversational adapters must provide the already-authenticated
  // chat/user identity of the existing Review owner contract.
  if(job.route.channel != "socket") {
    auto owner = target->find("user_id"), chat = target->find("chat_id");
    if(owner == target->end() || chat == target->end() || !memory::proposal::truthy(*owner) || !memory::proposal::truthy(*chat))
      return {OpenCode::refused, "Memory review requires an authenticated conversation route."};
  }
  namespace fs = std::filesystem;
  auto memory = fs::path(job.root) / "memory";
  std::error_code error;
  auto directory = fs::symlink_status(memory, error);
  if(absent_path(directory, error)) return absent(std::move(job.batch));
  if(error || !fs::is_directory(directory)) return {OpenCode::storage, "Native memory review directory unavailable."};
  auto catalog = memory / "archive.sqlite3";
  auto observed = fs::symlink_status(catalog, error);
  if(absent_path(observed, error)) return absent(std::move(job.batch));
  if(error || !fs::is_regular_file(observed)) return {OpenCode::storage, "Native memory review catalog unavailable."};

  // The coordinator executes unchanged on this FF work receipt's
  // storage-owner thread. No foreign DB object or synchronous secondary
  // lane is constructed on the resident owner.
  r::Store store;
  auto initialized = store.configure({catalog.string(), false, false, true});
  if(initialized.code == r::Code::missing) return absent(std::move(job.batch));
  if(!initialized.ok()) return {OpenCode::storage, "Native memory review catalog refused."};
  auto route = Json{{"endpoint_id", job.route.endpoint},
                    {"channel_kind", job.route.channel},
                    {"reply_target", std::move(*target)},
                    {"control_scope_key", job.route.scope},
                    {"correlation_id", job.route.correlation ? Json(*job.route.correlation) : Json(nullptr)}};
  c::Command command{
      c::Kind::get, std::move(job.batch), {}, {}, route.dump(), {}, std::move(job.timestamp), job.route.correlation.value_or("native-review-open"), true};
  bool unavailable = false;
  auto receipt = c::run(store, std::move(command), [&](c::FacetRequest) {
    unavailable = true;
    return c::FacetReply{c::FacetCode::unavailable, {}, {}, {}, {}, "Memory review provider receipt unavailable."};
  });
  auto closed = store.apply(r::Close{});
  if(!closed.status.ok() || !receipt.cleanup.ok()) return {OpenCode::storage, "Native memory review cleanup or settlement unconfirmed."};
  if(unavailable) return {OpenCode::unavailable, "Memory review provider receipt unavailable; no proposal submission was attempted."};
  if(!receipt.storage.ok()) {
    if(receipt.storage.code == r::Code::missing) return absent("specified");
    return {OpenCode::storage, "Native memory review transaction refused."};
  }
  if(receipt.domain.code != s::Code::ok) return {OpenCode::refused, std::move(receipt.domain.diagnostic)};
  auto state = s::decode(receipt.domain.state);
  if(!state) return {OpenCode::malformed, "Invalid durable memory review state."};
  auto const& source = state->value.at("source");
  auto label = c::string_fact(source.value("source_label", Json(nullptr))), task = c::string_fact(source.value("task_id", Json(nullptr)));
  if(!label || !task) return {OpenCode::malformed, "Invalid durable memory review source."};
  auto panel = s::project_panel(std::move(receipt.domain.state), {"overview", {}, {}, std::move(*label), std::move(*task), {}, false, true});
  if(panel.code != s::Code::ok) return {OpenCode::malformed, "Native memory review presentation refused."};
  auto body = ir::parse_json(panel.state);
  auto* value = std::get_if<Json>(&body);
  if(!value || !value->is_object() || !s::field(*value, "text", Json::value_t::string) || !s::field(*value, "items", Json::value_t::array))
    return {OpenCode::malformed, "Native memory review presentation malformed."};
  auto text = value->at("text").get<std::string>();
  for(auto const& item : value->at("items")) {
    if(!item.is_object() || !s::field(item, "title", Json::value_t::string) || !s::field(item, "text", Json::value_t::string))
      return {OpenCode::malformed, "Native memory review item malformed."};
    text += "\n\n" + item.at("title").get<std::string>() + "\n" + item.at("text").get<std::string>();
  }
  if(state->phase != s::S::Completed) text += "\n\nThis Native composition opens saved drafts; decision and submission controls are not yet bound.";
  return {OpenCode::ok, std::move(text)};
}

class ReviewAwaitable final : public flux_foundry::fast_awaitable_base<ReviewAwaitable, OpenResult, ReviewOpenError> {
  std::optional<OpenJob> job_;
  std::optional<OpenResult> result_;
  uv_work_t work_{};
  static void work(uv_work_t* request) noexcept {
    auto* self = static_cast<ReviewAwaitable*>(request->data);
    self->result_.emplace(open_review(std::move(*self->job_)));
  }
  static void joined(uv_work_t* request, int status) noexcept {
    auto* self = static_cast<ReviewAwaitable*>(request->data);
    self->job_.reset();
    if(!status && self->result_) self->resume(async_result_type(flux_foundry::value_tag, std::move(*self->result_)));
    else self->resume(async_result_type(flux_foundry::error_tag, ReviewOpenError{status ? status : UV_EIO}));
  }

public:
  using async_result_type = flux_foundry::result_t<OpenResult, ReviewOpenError>;
  explicit ReviewAwaitable(flux_foundry::result_t<OpenJob, ReviewOpenError>&& input) noexcept {
    if(input.has_value()) job_.emplace(std::move(input.value()));
  }
  bool available() const noexcept { return bool(job_); }
  int submit() noexcept {
    work_.data = this;
    auto status = job_->loop ? uv_queue_work(job_->loop, &work_, work, joined) : UV_EINVAL;
    if(status) {
      job_.reset();
      resume(async_result_type(flux_foundry::error_tag, ReviewOpenError{status}));
    }
    return 0;
  }
};
struct ReviewReceiver {
  using value_type = ReviewAwaitable::async_result_type;
  LocalCatalogueFrames* completion; // exact FF callback cell; consumed once on the owner lane
  void emplace(value_type&& result) noexcept {
    auto done = std::unique_ptr<LocalCatalogueFrames>(completion);
    OpenResult value = result.has_value() ? std::move(result.value()) : OpenResult{OpenCode::storage, "Native memory review work receipt unavailable."};
    channel::HumanFrames frames;
    if(value.code == OpenCode::ok) {
      frames.emplace_back(channel::TextDelta{std::move(value.text)});
      frames.emplace_back(channel::Completed{channel::CompletionKind::control, channel::FinishReason::stop});
    } else frames.emplace_back(channel::PresentationFailure{channel::FailureKind::terminal, std::move(value.text)});
    (*done)(std::move(frames));
  }
};
}
Enqueue open_memory_review(uv_loop_s& loop, std::string root, std::string batch, channel::UserRoute route, LocalCatalogueFrames done) noexcept {
  auto now = dialogue_timestamp();
  if(!now || !done || root.empty() || batch.size() > 256 || batch.find('\0') != batch.npos) return Enqueue::invalid;
  static constexpr auto blueprint = flux_foundry::make_blueprint<OpenJob, ReviewOpenError>() | ff_static::await_inline<ReviewAwaitable>() | flux_foundry::end();
  auto completion = std::unique_ptr<LocalCatalogueFrames>(new(std::nothrow) LocalCatalogueFrames(std::move(done)));
  if(!completion) return Enqueue::full;
  ReviewReceiver receiver{completion.get()};
  auto runner = flux_foundry::make_runner_view(blueprint, receiver);
  // The FF receiver is nothrow-copyable, but one accepted terminal owns
  // this unique completion cell. A non-admitted runner returns it here.
  auto* transferred = completion.release();
  if(!runner(OpenJob{&loop, std::move(root), std::move(batch), std::move(*now), std::move(route)})) {
    delete transferred;
    return Enqueue::full;
  }
  return Enqueue::queued;
}
}
