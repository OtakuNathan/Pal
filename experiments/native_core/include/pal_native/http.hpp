#pragma once

#include "pal_native/upload.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

struct uv_loop_s;

namespace pal::native_v1::http {

// HTTP framing only. No endpoint identity, credentials, model schema or
// provider-specific interpretation belongs to this interface.
struct Header { std::string name, value; };
enum class Framing { bytes, auto_sse };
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
    std::optional<ChunkBody> chunk_body=std::nullopt;
};
struct Head { unsigned status; std::vector<Header> headers; ReceivedFraming framing; };
struct Chunk { std::string bytes; };
struct SseEvent { std::string event, id, data; std::optional<std::uint64_t> retry_ms; };
struct Activity {};
struct End {};
struct Cancelled {};
enum class FailureKind { invalid_request, unavailable, closed, limit, network, protocol, timeout, internal };
enum class SubmissionExtent { not_connected, unknown, headers_received };
struct Failure {
    FailureKind kind;
    SubmissionExtent extent;
    int transport_code = 0;
};
using Admission = std::variant<RequestId, Failure>;
using Observation = std::variant<Head, Chunk, SseEvent, Activity, End, Cancelled, Failure>;

enum class NextAdmission { queued, unknown, busy, closed };
// One borrowed continuation per next(). The receiver remains alive until the
// exactly-one resume; callbacks run on the supplied owner loop, never inside
// libcurl's callback stack. Cancellation is also an observation.
struct Receiver {
    virtual void resume(Observation&&) noexcept = 0;
    virtual ~Receiver() = default;
};

// Construct and use on the thread owning the supplied uv loop. A pool
// permanently retires; handles already issued may still drain. Destruction
// cancels and joins its uv handles asynchronously via self-owned state;
// the loop must continue to run until those handles close. No blocking wait.
class Pool final {
public:
    explicit Pool(uv_loop_s&, std::size_t capacity = 8, std::optional<std::string> ca_bundle = {},
                  ProxyPolicy proxy = ProxyPolicy::environment);
    ~Pool();
    Pool(Pool const&) = delete;
    Pool& operator=(Pool const&) = delete;
    static UploadChunk seal_upload_chunk(std::string bytes);
    Admission submit(Request) noexcept;
    NextAdmission next(RequestId, Receiver&) noexcept;
    bool cancel(RequestId) noexcept;
    void retire() noexcept;
    void shutdown() noexcept;
    bool closed() const noexcept;
private:
    struct State;
    std::shared_ptr<State> state_;
};

} // namespace pal::native_v1::http
