#pragma once

#include "pal_native/upload.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <concepts>
#include <optional>
#include <string>
#include <variant>
#include <vector>

struct uv_loop_s;

namespace pal::native_v1::http {

// HTTP framing only. No endpoint identity, credentials, model schema or
// provider-specific interpretation belongs to this interface.
struct Header {
    std::string name, value;
    bool operator==(Header const&) const = default;
};
enum class Framing { bytes, auto_sse };
enum class TimeoutMode { total, network_inactivity };
enum class ProxyPolicy { environment, direct };
enum class ReceivedFraming { bytes, sse };
struct RequestId {
    std::uint64_t value;
    friend bool operator==(RequestId, RequestId) = default;
};
struct Request {
    std::string method, url;
    std::vector<Header> headers;
    std::optional<std::string> body;
    Framing framing = Framing::bytes;
    std::uint32_t timeout_ms = 30'000;
    std::size_t max_response_bytes = 64 * 1024 * 1024;
    std::size_t max_event_bytes = 8 * 1024 * 1024;
    // Optional fixed-length immutable source, mutually exclusive with body.
    // Only transfer-owned refs are reclaimed as libcurl consumes bytes.
    std::optional<ChunkBody> chunk_body = std::nullopt;
    TimeoutMode timeout_mode = TimeoutMode::total;
};
struct Head {
    unsigned status;
    std::vector<Header> headers;
    ReceivedFraming framing;
};
struct Chunk {
    std::string bytes;
};
struct SseEvent {
    std::string event, id, data;
    std::optional<std::uint64_t> retry_ms;
};
struct Activity {};
struct End {};
struct Cancelled {};
enum class FailureKind {
    invalid_request,
    unavailable,
    closed,
    limit,
    network,
    protocol,
    timeout,
    internal
};
enum class SubmissionExtent { not_connected, unknown, headers_received };
struct Failure {
    FailureKind kind;
    SubmissionExtent extent;
    int transport_code = 0;
};
using Admission = std::variant<RequestId, Failure>;
using Observation = std::variant<Head, Chunk, SseEvent, Activity, End, Cancelled, Failure>;

enum class NextAdmission { queued, unknown, busy, closed };
// One owning continuation pin per next(). Callbacks run on the supplied
// owner loop, never inside libcurl's callback stack. Cancellation is also
// an observation.
struct Receiver {
    virtual void resume(Observation&&) noexcept = 0;
    virtual ~Receiver() = default;
};
// Move-only lifetime receipt. A one-shot module callback transfers sole
// ownership; a genuinely shared exchange may retain its own lifetime.
// FF transfers one retained intrusive reference without a second control block.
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
        requires std::derived_from<T, Receiver>
    static ReceiverPin own(std::unique_ptr<T> receiver) noexcept {
        return ReceiverPin(Intrusive(
            receiver.release(), [](Receiver* value) noexcept { delete static_cast<T*>(value); }));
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
    void resume(Observation value) && noexcept {
        auto keep = std::move(*this);
        if (!keep)
            std::terminate();
        keep.address()->resume(std::move(value));
    }
};

// The port owns a one-shot callback after admission. No intermediate
// std::function or shared control block is needed.
template <class F> ReceiverPin owned_receiver(F callback) noexcept {
    static_assert(std::is_nothrow_move_constructible_v<F>);
    struct Callback final : Receiver {
        F fn;
        explicit Callback(F value) noexcept : fn(std::move(value)) {}
        void resume(Observation&& value) noexcept override {
            fn(std::move(value));
        }
    };
    return ReceiverPin::own(
        std::unique_ptr<Callback>(new (std::nothrow) Callback(std::move(callback))));
}

// Construct and use on the thread owning the supplied uv loop. A pool
// permanently retires; handles already issued may still drain. Destruction
// cancels and joins its uv handles asynchronously via self-owned state;
// the loop must continue to run until those handles close. No blocking wait.
enum class PoolInitCode {
    ok,
    invalid_capacity,
    curl_global,
    backend,
    multi,
    timer,
    wake,
    options,
    allocation,
    socket
};
struct PoolInitStatus {
    PoolInitCode code = PoolInitCode::ok;
    int system = 0;
    explicit operator bool() const noexcept {
        return code == PoolInitCode::ok;
    }
};
struct PoolInit;
class Pool final {
  public:
    // A unix_socket, when set, is the file every URL of this pool is carried
    // over in place of its host: the host is then only a name, and an https URL
    // is refused at submission. It must be absolute and fit a socket address;
    // anything else refuses the pool (PoolInitCode::socket), never a fallback.
    [[nodiscard]] static PoolInit create(uv_loop_s&, std::size_t capacity = 8,
                                         std::optional<std::string> ca_bundle = {},
                                         ProxyPolicy proxy = ProxyPolicy::environment,
                                         std::optional<std::string> unix_socket = {}) noexcept;
    ~Pool();
    Pool(Pool const&) = delete;
    Pool& operator=(Pool const&) = delete;
    static UploadChunk seal_upload_chunk(std::string bytes);
    // A sealed text pin carries an immutable complete UTF-8 proof.
    static UploadChunk seal_upload_text_chunk(std::string bytes);
    Admission submit(Request) noexcept;
    NextAdmission next(RequestId, ReceiverPin) noexcept;
    bool cancel(RequestId) noexcept;
    void retire() noexcept;
    void shutdown() noexcept;
    bool closed() const noexcept;

  private:
    struct State;
    explicit Pool(std::unique_ptr<State> state) noexcept;
    std::unique_ptr<State> state_;
};

struct PoolInit {
    PoolInitStatus status{};
    std::unique_ptr<Pool> pool{};
    explicit operator bool() const noexcept {
        return bool(status) && bool(pool);
    }
};

} // namespace pal::native_v1::http
