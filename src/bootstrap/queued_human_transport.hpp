#pragma once
#include "local_socket.hpp"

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
struct QueueOpenReceipt {
    int fd = -1;
    bool interactive = false;
    bool sleep_notice = false;
    bool model_confirmation = false;
    bool cache_notice = false, cache_hot_result = false, reset_confirmation = false,
         model_menu = false, control_panel = false, task_notice = false;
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
inline constexpr std::string_view sleep_notice_text =
    "切换记忆后端将触发 Pal 睡眠。睡眠期间暂不接收新对话，完成切换后会恢复。";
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
class HumanQueuePort {
  public:
    virtual std::string auth_fields() noexcept {
        return {};
    }
    virtual IngressFence fence(bool) noexcept {
        return IngressFence::unsupported;
    }
    virtual bool open(std::string root, channel::ExternalChannelDeclaration) noexcept = 0;
    virtual bool interaction_capable() const noexcept {
        return false;
    }
    virtual bool model_confirmation_capable() const noexcept {
        return false;
    }
    virtual bool reset_confirmation_capable() const noexcept {
        return false;
    }
    virtual bool model_menu_capable() const noexcept {
        return false;
    }
    virtual bool control_panel_capable() const noexcept {
        return false;
    }
    virtual bool sleep_notice_capable() const noexcept {
        return false;
    }
    virtual bool cache_notice_capable() const noexcept {
        return false;
    }
    virtual bool cache_hot_result_capable() const noexcept {
        return false;
    }
    virtual LocalDeliveryCode submit_cache_notice(QueuedCacheNotice) noexcept {
        return LocalDeliveryCode::wrong_route;
    }
    virtual std::optional<HumanRouteFacts> task_default() const noexcept {
        return {};
    }
    virtual LocalDeliveryCode submit_task_notice(QueuedTaskNotice) noexcept {
        return LocalDeliveryCode::wrong_route;
    }
    virtual LocalDeliveryCode submit_sleep_notice(QueuedSleepNotice) noexcept {
        return LocalDeliveryCode::wrong_route;
    }
    // Optional mount-owned nonblocking datagram sender. Valid until close.
    virtual bool tool_activity() const noexcept {
        return false;
    }
    virtual int echo_fd() const noexcept {
        return -1;
    }
    // A physical sidecar sends a bounded Portal stream on the wake socket.
    // In-process queues continue to use the one-byte notification pipe.
    virtual bool framed_ingress() const noexcept {
        return false;
    }
    virtual bool receive_ready() noexcept {
        return false;
    }
    virtual int wake_fd() noexcept = 0; // nonblocking pipe, live until close
    virtual QueuedHumanIngress take_input() noexcept = 0;
    // Only the owner of an exact live reply exports private persistence facts.
    // Missing authority is a typed refusal, never a fabricated empty target.
    virtual QueueRouteSnapshot route_snapshot(QueueRouteKey) noexcept = 0;
    virtual LocalDeliveryCode submit(QueuedHumanPresentation) noexcept = 0;
    virtual QueuedHumanDelivery take_receipt() noexcept = 0;
    virtual bool close() noexcept = 0;
    virtual ~HumanQueuePort() = default;
};
// Construction is on the resident lane; the queue port and its native
// transport are both uniquely owned by that slot.
std::unique_ptr<HumanPhysicalTransport>
make_queued_human_transport(uv_loop_s*, channel::ExternalChannelDeclaration, std::uint64_t prefix,
                            std::unique_ptr<HumanQueuePort>) noexcept;
}
