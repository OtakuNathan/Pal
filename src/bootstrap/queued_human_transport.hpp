#pragma once
#include "local_socket.hpp"
#include <deque>
#include "../include/pal_native/port.hpp"

namespace pal::native_v1::bootstrap {
// The language edge exchanges detached, normalized values only. These calls
// are bounded non-blocking queue operations, never physical network I/O.
struct QueuedHumanInput {
  std::string actor, request;
  std::uint64_t route_token;
  std::variant<std::string, history::HumanBody> body;
  std::optional<HumanInteractionSelection> interaction{};
};
struct QueueRouteKey {
  std::string request;
  std::uint64_t token;
  bool remember = false;
};
struct QueueRouteSnapshot {
  std::optional<std::string> reply_target;
};
// Legacy tuples and Portal frames use the same ordered flag prefix,
// followed by the optional task destination. The wire stays unchanged.
inline constexpr std::array queue_flag_order{ChannelCapabilities::interaction,  ChannelCapabilities::sleep_notice,     ChannelCapabilities::model_confirmation,
                                             ChannelCapabilities::cache_notice, ChannelCapabilities::cache_hot_result, ChannelCapabilities::reset_confirmation,
                                             ChannelCapabilities::model_menu,   ChannelCapabilities::control_panel,    ChannelCapabilities::task_notice};
[[nodiscard]] constexpr bool valid_queue_capabilities(ChannelCapabilities flags) noexcept {
  return (!supports(flags, ChannelCapabilities::cache_hot_result) || supports(flags, ChannelCapabilities::cache_notice)) &&
         (!supports(flags, control_cards) || supports(flags, ChannelCapabilities::interaction));
}
struct QueueOpenReceipt {
  int fd = -1;
  ChannelCapabilities capabilities{};
  std::optional<HumanRouteFacts> task_default{};
};
enum class QueueRead { empty, failed };
using QueuedHumanIngress = std::variant<QueueRead, QueuedHumanInput>;
struct QueuedHumanPresentation {
  std::uint64_t ticket;
  std::string request;
  std::uint64_t route_token;
  channel::HumanFrames frames;
  std::size_t extent;
  LocalDeliveryKind kind;
};
struct QueuedTaskNotice {
  std::uint64_t ticket;
  std::string scope, reply_target, delivery_id;
  TaskContent content;
};
// Fixed Memory maintenance presentation. The provider already owns the
// selected handle; this is a matching proof rather than an address.
inline constexpr std::string_view sleep_notice_text = "切换记忆后端将触发 Pal 睡眠。睡眠期间暂不接收新对话，完成切换后会恢复。";
struct QueuedSleepNotice {
  std::uint64_t ticket;
  std::string request, reply_target;
};
struct QueuedCacheNotice {
  std::uint64_t ticket;
  std::string request, reply_target;
  CacheNoticeProjection projection;
};
// Completion order is independent of submission order. Return each accepted
// ticket exactly once on its originating transport, with its own byte count.
struct QueuedHumanReceipt {
  std::uint64_t ticket;
  LocalDeliveryCode code;
  std::size_t written;
};
using QueuedHumanDelivery = std::variant<QueueRead, QueuedHumanReceipt>;
// A queue generation owns its nonblocking wake descriptor until close.
// Framed ingress reads one bounded Portal stream. Pipe queues only signal.
// Route snapshots export private facts for the exact live reply or refuse.
class HumanQueuePort {
  using Self = HumanQueuePort;
  struct Operations {
    std::string (*auth_fields)(Self*) noexcept;
    IngressFence (*fence)(Self*, bool) noexcept;
    void (*request_fence)(Self*, uv_loop_t*, bool, FenceDone) noexcept;
    void (*request_close)(Self*, uv_loop_t*, OpeningDone) noexcept;
    bool (*prepare)(Self*, uv_loop_t*, std::string, channel::ExternalChannelDeclaration, OpeningDone) noexcept;
    bool (*open)(Self*, std::string, channel::ExternalChannelDeclaration) noexcept;
    ChannelCapabilities (*capabilities)(Self const*) noexcept;
    LocalDeliveryCode (*submit_cache_notice)(Self*, QueuedCacheNotice) noexcept;
    std::optional<HumanRouteFacts> (*task_default)(Self const*) noexcept;
    LocalDeliveryCode (*submit_task_notice)(Self*, QueuedTaskNotice) noexcept;
    LocalDeliveryCode (*submit_sleep_notice)(Self*, QueuedSleepNotice) noexcept;
    bool (*tool_activity)(Self const*) noexcept;
    int (*echo_fd)(Self const*) noexcept;
    bool (*framed_ingress)(Self const*) noexcept;
    bool (*receive_ready)(Self*) noexcept;
    int (*wake_fd)(Self*) noexcept;
    QueuedHumanIngress (*take_input)(Self*) noexcept;
    QueueRouteSnapshot (*route_snapshot)(Self*, QueueRouteKey) noexcept;
    LocalDeliveryCode (*submit)(Self*, QueuedHumanPresentation) noexcept;
    QueuedHumanDelivery (*take_receipt)(Self*) noexcept;
    bool (*accept_input)(Self*, QueuedHumanInput const*) noexcept;
    void (*isolate)(Self*, std::deque<QueuedHumanInput>*) noexcept;
    bool (*close)(Self*) noexcept;
    void (*destroy)(Self*) noexcept;
  };
  Operations const* const ops_;
  template <class, class> friend class port::Instance;
  friend struct port::Release<Self>;
  explicit HumanQueuePort(Operations const* ops) noexcept : ops_(ops) {}
  ~HumanQueuePort() = default;
  template <class Box> static consteval Operations bind() {
    using Impl = typename Box::Target;
    return {.auth_fields = Box::template method<&Impl::auth_fields>(),
            .fence = Box::template method<&Impl::fence>(),
            .request_fence =
                [](Self* self, uv_loop_t* loop, bool pause, FenceDone done) noexcept {
                  if constexpr(requires { &Impl::request_fence; }) Box::get(self)->request_fence(loop, pause, transfer::move(done));
                  else done(Box::get(self)->fence(pause));
                },
            .request_close =
                [](Self* self, uv_loop_t* loop, OpeningDone done) noexcept {
                  if constexpr(requires { &Impl::request_close; }) Box::get(self)->request_close(loop, transfer::move(done));
                  else done(Box::get(self)->close());
                },
            .prepare =
                [](Self* self, uv_loop_t* loop, std::string root, channel::ExternalChannelDeclaration endpoint, OpeningDone done) noexcept {
                  if constexpr(requires { &Impl::prepare_open; })
                    return Box::get(self)->prepare_open(loop, transfer::move(root), transfer::move(endpoint), transfer::move(done));
                  else return false;
                },
            .open = Box::template method<&Impl::open>(),
            .capabilities = Box::template method<&Impl::capabilities>(),
            .submit_cache_notice = Box::template method<&Impl::submit_cache_notice>(),
            .task_default = Box::template method<&Impl::task_default>(),
            .submit_task_notice = Box::template method<&Impl::submit_task_notice>(),
            .submit_sleep_notice = Box::template method<&Impl::submit_sleep_notice>(),
            .tool_activity = Box::template method<&Impl::tool_activity>(),
            .echo_fd = Box::template method<&Impl::echo_fd>(),
            .framed_ingress = Box::template method<&Impl::framed_ingress>(),
            .receive_ready = Box::template method<&Impl::receive_ready>(),
            .wake_fd = Box::template method<&Impl::wake_fd>(),
            .take_input = Box::template method<&Impl::take_input>(),
            .route_snapshot = Box::template method<&Impl::route_snapshot>(),
            .submit = Box::template method<&Impl::submit>(),
            .take_receipt = Box::template method<&Impl::take_receipt>(),
            .accept_input =
                [](Self* self, QueuedHumanInput const* input) noexcept {
                  if constexpr(requires { &Impl::accept_input; }) return Box::get(self)->accept_input(input);
                  else return true;
                },
            .isolate =
                [](Self* self, std::deque<QueuedHumanInput>* inputs) noexcept {
                  if constexpr(requires { &Impl::isolate; }) Box::get(self)->isolate(inputs);
                },
            .close = Box::template method<&Impl::close>(),
            .destroy = Box::destroy};
  }

public:
  HumanQueuePort(HumanQueuePort const&) = delete;
  HumanQueuePort& operator=(HumanQueuePort const&) = delete;
  std::string auth_fields() noexcept { return ops_->auth_fields(this); }
  IngressFence fence(bool pause) noexcept { return ops_->fence(this, transfer::move(pause)); }
  void request_fence(uv_loop_t* loop, bool pause, FenceDone done) noexcept { ops_->request_fence(this, loop, pause, transfer::move(done)); }
  void request_close(uv_loop_t* loop, OpeningDone done) noexcept { ops_->request_close(this, loop, transfer::move(done)); }
  bool prepare(uv_loop_t* loop, std::string root, channel::ExternalChannelDeclaration endpoint, OpeningDone done) noexcept {
    return ops_->prepare(this, loop, transfer::move(root), transfer::move(endpoint), transfer::move(done));
  }
  bool open(std::string root, channel::ExternalChannelDeclaration endpoint) noexcept {
    return ops_->open(this, transfer::move(root), transfer::move(endpoint));
  }
  ChannelCapabilities capabilities() const noexcept { return ops_->capabilities(this); }
  LocalDeliveryCode submit_cache_notice(QueuedCacheNotice notice) noexcept { return ops_->submit_cache_notice(this, transfer::move(notice)); }
  std::optional<HumanRouteFacts> task_default() const noexcept { return ops_->task_default(this); }
  LocalDeliveryCode submit_task_notice(QueuedTaskNotice notice) noexcept { return ops_->submit_task_notice(this, transfer::move(notice)); }
  LocalDeliveryCode submit_sleep_notice(QueuedSleepNotice notice) noexcept { return ops_->submit_sleep_notice(this, transfer::move(notice)); }
  bool tool_activity() const noexcept { return ops_->tool_activity(this); }
  int echo_fd() const noexcept { return ops_->echo_fd(this); }
  bool framed_ingress() const noexcept { return ops_->framed_ingress(this); }
  bool receive_ready() noexcept { return ops_->receive_ready(this); }
  int wake_fd() noexcept { return ops_->wake_fd(this); }
  QueuedHumanIngress take_input() noexcept { return ops_->take_input(this); }
  QueueRouteSnapshot route_snapshot(QueueRouteKey request) noexcept { return ops_->route_snapshot(this, transfer::move(request)); }
  LocalDeliveryCode submit(QueuedHumanPresentation value) noexcept { return ops_->submit(this, transfer::move(value)); }
  QueuedHumanDelivery take_receipt() noexcept { return ops_->take_receipt(this); }
  bool accept_input(QueuedHumanInput const* input) noexcept { return ops_->accept_input(this, input); }
  void isolate(std::deque<QueuedHumanInput>* inputs) noexcept { ops_->isolate(this, inputs); }
  bool close() noexcept { return ops_->close(this); }
};
// Construction is on the resident lane; the queue port and its native
// transport are both uniquely owned by that slot.
port::Owner<HumanPhysicalTransport> make_queued_human_transport(uv_loop_s*, channel::ExternalChannelDeclaration, std::uint64_t prefix,
                                                                port::Owner<HumanQueuePort>) noexcept;
}
