#pragma once
#include "pal_native/receiver_pin.hpp"
#include "pal_native/http.hpp"
#include "pal_native/thread_affinity.hpp"

namespace pal::native_v1::ws {

// Upgrade and RFC 6455 message framing only. Connection identity and lifetime
// have no provider/model semantics; upper codecs decide when to reuse it.
struct Connect {
    std::string url;
    std::vector<http::Header> headers;
    http::ProxyPolicy proxy = http::ProxyPolicy::environment;
    std::optional<std::string> ca_bundle;
    std::uint32_t timeout_ms = 10'000;
    std::size_t max_message_bytes = 64 * 1024 * 1024;
};
enum class MessageKind { text, binary };
struct Message {
    MessageKind kind;
    std::string bytes;
};
struct Open {};
struct Send {
    Message message;
    std::uint32_t timeout_ms;
    // Optional immutable byte manifest for this single WebSocket message.
    // The contiguous message body must be empty when these pins are supplied.
    std::optional<http::ChunkBody> chunks{};
};
struct Receive {
    std::uint32_t timeout_ms;
};
struct Probe {};
using Action = std::variant<Open, Send, Receive, Probe>;
struct Opened {
    std::vector<http::Header> headers;
};
struct Sent {};
struct Available {
    bool open;
};
struct Closed {
    std::optional<unsigned> code;
    std::string reason;
};
// libcurl may reject an upgrade before delivering the response body. Do not
// represent a partial/absent body as a complete provider diagnostic.
struct Rejected {
    unsigned status;
    std::vector<http::Header> headers;
    std::string body;
    bool body_complete;
};
enum class Extent { not_connected, connected, send_uncertain };
struct Failure {
    http::FailureKind kind;
    Extent extent;
    int transport_code = 0;
};
struct Cancelled {};
using Result = std::variant<Opened, Sent, Message, Available, Closed, Rejected, Failure, Cancelled>;
enum class Admission { queued, busy, closed, invalid };
using Receiver = transport_detail::Receiver<Result>;
using ReceiverPin = transport_detail::ReceiverPin<Result>;
enum class InitCode {
    curl_global,
    backend,
    wake,
    timer,
    deadline,
    allocation,
    closed,
    capacity,
    wrong_owner
};
struct InitFailure {
    InitCode code;
    int system = 0;
};
// All methods and completion callbacks belong to the supplied loop. At most
// one operation and one prefetched complete message per connection. Shutdown
// permanently detaches transport before returning its pending cancellation;
// libuv handle close callbacks own their storage until the loop drains.
class Connection final {
    struct State;
    // Only the owner lane can touch active. Revocation removes the
    // connection from the slot before the last libuv close retires it.
    // An already issued port can keep an empty slot but never resurrect it.
    struct Slot {
        const ThreadAffinity owner{};
        std::unique_ptr<State> active;
        Slot() noexcept;
        ~Slot() noexcept;
    };
    using Ticket = flux_foundry::lite_ptr<Slot>;
    Ticket slot_;
    struct Key {};

  public:
    explicit Connection(Key) noexcept;
    class Port {
        friend class Connection;
        Ticket slot_;
        explicit Port(Ticket slot) noexcept : slot_(transfer::move(slot)) {}

      public:
        Port() noexcept = default;
        explicit operator bool() const noexcept {
            return bool(slot_);
        }
        Admission submit(Action, ReceiverPin) const noexcept;
    };
    using Creation = std::variant<std::unique_ptr<Connection>, InitFailure>;
    [[nodiscard]] static Creation create(uv_loop_s*, Connect) noexcept;
    ~Connection();
    Connection(Connection const&) = delete;
    Connection& operator=(Connection const&) = delete;
    Port port() const noexcept;
    Admission submit(Action action, ReceiverPin pin) noexcept {
        return port().submit(transfer::move(action), transfer::move(pin));
    }
    void shutdown() noexcept;
};
}
