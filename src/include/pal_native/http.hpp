#pragma once
#include "transfer.hpp"
#include "pal_native/http_header.hpp"
#include "pal_native/receiver_pin.hpp"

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
using Receiver = transport_detail::Receiver<Observation>;
using ReceiverPin = transport_detail::ReceiverPin<Observation>;
template <class F> ReceiverPin owned_receiver(F callback) noexcept {
    return ReceiverPin::callback(transfer::move(callback));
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
    [[nodiscard]] static PoolInit create(uv_loop_s*, std::size_t capacity,
                                         std::optional<std::string> ca_bundle, ProxyPolicy proxy,
                                         std::optional<std::string> unix_socket) noexcept;
    [[nodiscard]] static PoolInit create(uv_loop_s*, std::size_t, std::optional<std::string>,
                                         ProxyPolicy) noexcept;
    [[nodiscard]] static PoolInit create(uv_loop_s*, std::size_t) noexcept;
    ~Pool();
    Pool(Pool const&) = delete;
    Pool& operator=(Pool const&) = delete;
    static UploadChunk seal_upload_chunk(std::string bytes);
    // A sealed text pin carries an immutable complete UTF-8 proof.
    static UploadChunk seal_upload_text_chunk(std::string bytes);
    Admission submit(Request) noexcept;
    NextAdmission next(RequestId, ReceiverPin) noexcept;
    // Queue on this loop. A rejected offer leaves the typed owner with its
    // caller. On success only the receiver travels, never the slot address.
    template <class T>
        requires std::derived_from<T, Receiver>
    [[nodiscard]] NextAdmission try_next(RequestId id, std::unique_ptr<T>* receiver) noexcept {
        auto admission = next_slot(id, receiver && *receiver);
        if (auto* error = std::get_if<NextAdmission>(&admission))
            return *error;
        return queue(std::get<Slot*>(admission), ReceiverPin::own(std::exchange(*receiver, {})));
    }
    bool cancel(RequestId) noexcept;
    void retire() noexcept;
    void shutdown() noexcept;
    bool closed() const noexcept;

  private:
    // Owner-lane borrow, consumed synchronously before any callback or IO.
    using Slot = std::optional<ReceiverPin>;
    using SlotResult = std::variant<NextAdmission, Slot*>;
    [[nodiscard]] SlotResult next_slot(RequestId, bool valid) noexcept;
    [[nodiscard]] NextAdmission queue(Slot*, ReceiverPin) noexcept;
    struct State;
    struct Key {};

  public:
    explicit Pool(Key, std::unique_ptr<State> state) noexcept;

  private:
    std::unique_ptr<State> state_;
};

struct PoolInit {
    PoolInitStatus status{};
    std::unique_ptr<Pool> pool{};
    explicit operator bool() const noexcept {
        return bool(status) && bool(pool);
    }
};

inline PoolInit Pool::create(uv_loop_s* loop, std::size_t capacity, std::optional<std::string> ca,
                             ProxyPolicy proxy) noexcept {
    return create(loop, capacity, transfer::move(ca), proxy, {});
}
inline PoolInit Pool::create(uv_loop_s* loop, std::size_t capacity) noexcept {
    return create(loop, capacity, {}, ProxyPolicy::environment);
}
} // namespace pal::native_v1::http
