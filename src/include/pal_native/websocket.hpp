#pragma once
#include "pal_native/http.hpp"
#include <thread>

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
struct Receiver {
    virtual void resume(Result&&) noexcept = 0;
    virtual ~Receiver() = default;
};
// A receipt owns its receiver until the one joined delivery. FF awaitables
// retain their intrusive frame; other callers may supply a genuine owner pin.
class ReceiverPin {
    using Intrusive = std::unique_ptr<Receiver, void (*)(Receiver*) noexcept>;
    std::variant<std::monostate, std::shared_ptr<Receiver>, Intrusive> value_;
    explicit ReceiverPin(Intrusive value) noexcept : value_(std::move(value)) {}
    Receiver* address() const noexcept {
        if (auto* shared = std::get_if<std::shared_ptr<Receiver>>(&value_))
            return shared->get();
        if (auto* intrusive = std::get_if<Intrusive>(&value_))
            return intrusive->get();
        return nullptr;
    }

  public:
    ReceiverPin() noexcept = default;
    explicit ReceiverPin(std::shared_ptr<Receiver> value) noexcept : value_(std::move(value)) {}
    ReceiverPin(ReceiverPin&&) noexcept = default;
    ReceiverPin& operator=(ReceiverPin&&) noexcept = default;
    ReceiverPin(ReceiverPin const&) = delete;
    ReceiverPin& operator=(ReceiverPin const&) = delete;
    explicit operator bool() const noexcept {
        return address() != nullptr;
    }
    template <class T>
        requires(std::derived_from<T, Receiver> &&
                 requires(T& value) {
                     { value.retain() } noexcept;
                     { value.release() } noexcept;
                 })
    static ReceiverPin retain_intrusive(T& receiver) noexcept {
        receiver.retain();
        return ReceiverPin(Intrusive(
            &receiver, [](Receiver* value) noexcept { static_cast<T*>(value)->release(); }));
    }
    void resume(Result value) && noexcept {
        auto keep = std::move(*this);
        if (!keep)
            std::terminate();
        keep.address()->resume(std::move(value));
    }
};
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
    explicit Connection(std::unique_ptr<State>) noexcept;
    std::unique_ptr<State> state_;

  public:
    // A non-reusable value capability can be staged in an FF frame. It
    // resolves only on the owning lane; destruction revokes admission.
    class Port {
        friend class Connection;
        std::uint64_t identity_ = 0;
        std::thread::id owner_{};
        explicit Port(std::uint64_t identity, std::thread::id owner) noexcept
            : identity_(identity), owner_(owner) {}

      public:
        Port() noexcept = default;
        explicit operator bool() const noexcept {
            return identity_ != 0;
        }
        Admission submit(Action, ReceiverPin) const noexcept;
    };
    using Creation = std::variant<std::unique_ptr<Connection>, InitFailure>;
    [[nodiscard]] static Creation create(uv_loop_s&, Connect) noexcept;
    ~Connection();
    Connection(Connection const&) = delete;
    Connection& operator=(Connection const&) = delete;
    Port port() const noexcept;
    Admission submit(Action action, ReceiverPin pin) noexcept {
        return port().submit(std::move(action), std::move(pin));
    }
    void shutdown() noexcept;
};
}
