#pragma once
#include "pal_native/http.hpp"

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
enum class Admission { queued, busy, closed };
struct Receiver {
  virtual void resume(Result&&) noexcept = 0;
  virtual ~Receiver() = default;
};
// All methods and completion callbacks belong to the supplied loop. At most
// one operation and one prefetched complete message per connection. Shutdown
// permanently detaches transport before returning its pending cancellation;
// libuv handle close callbacks own their storage until the loop drains.
class Connection final {
public:
  Connection(uv_loop_s&, Connect);
  ~Connection();
  Connection(Connection const&) = delete;
  Connection& operator=(Connection const&) = delete;
  Admission submit(Action, Receiver&) noexcept;
  void shutdown() noexcept;

private:
  struct State;
  std::shared_ptr<State> state_;
};
}
