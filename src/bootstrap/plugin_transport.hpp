#pragma once
#include "../include/pal_native/stdio_line.hpp"
#include "../include/pal_native/storage/owner.hpp"
#include "../include/pal_native/transfer.hpp"
#include <pal_native/plugin_service.hpp>
#include "sidecar_once.hpp"
#include <uv.h>
#include <cerrno>
#include <cstdio>
#include <algorithm>
#include <vector>
#include <list>
#include "pal_native/interop/uv/handle.hpp"
#include "pal_native/read_range.hpp"
#include <functional>
#include <pal_native/sidecar.hpp>
#include <memory>
#include <optional>
#include <sys/socket.h>
#include <unistd.h>

namespace pal::native_v1::bootstrap::plugin_transport {
namespace rpc = portal::typed_rpc;
namespace wire = portal::wire;
using Bytes = wire::bytes;
inline constexpr wire::limits limits{2 * 1024 * 1024};
// One loop owns the stream. A fatal framing error retires all outstanding calls.
struct Trouble {
    int system;
    wire::errc protocol;
    bool submitted;
};
using Reply = std::variant<Bytes, Trouble>;
using Done = sidecar_host::Once<Reply>;
using Response = std::variant<sidecar::Receipt, Trouble>;
using Deadline = std::optional<std::uint64_t>;
using ResponsePort = sidecar_host::Once<Response>;
// The descriptor itself is the ownership token. A socket does not need
// storage separate from the channel or generation which owns it.
class Socket {
    int fd_{-1};

  public:
    Socket() = default;
    explicit Socket(int fd) noexcept : fd_(fd) {}
    Socket(Socket const&) = delete;
    Socket& operator=(Socket const&) = delete;
    Socket(Socket&& source) noexcept : fd_(std::exchange(source.fd_, -1)) {}
    ~Socket() {
        reset();
    }
    explicit operator bool() const noexcept {
        return fd_ >= 0;
    }
    int operator*() const noexcept {
        return fd_;
    }
    [[nodiscard]] Socket take() noexcept {
        return Socket(std::exchange(fd_, -1));
    }
    void reset() noexcept {
        if (fd_ >= 0 && ::close(std::exchange(fd_, -1)) != 0)
            stdio::line(stderr, {"sidecar socket close failed (", std::to_string(errno), ")"});
    }
    void reset(Socket next) noexcept {
        reset();
        fd_ = std::exchange(next.fd_, -1);
    }
};
struct Pair {
    Socket host, child;
};
inline std::variant<Pair, int> open_pair(int kind) noexcept {
    int pair[2];
    if (int rc = uv_socketpair(kind, 0, pair, UV_NONBLOCK_PIPE, 0))
        return rc;
    Socket host(pair[0]), child(pair[1]);
#ifdef SO_NOSIGPIPE
    int on = 1;
    if (::setsockopt(*host, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on))
        return uv_translate_sys_error(errno);
#endif
    return Pair{transfer::move(host), transfer::move(child)};
}
inline std::variant<Pair, int> open_pair() noexcept {
    return open_pair(SOCK_STREAM);
}
using Demand = std::function<void(sidecar::Request)>;
struct Watch final : uv_poll_t {
    struct Alarm final : uv_timer_t {
        static void dispose(uv_handle_t* handle) noexcept {
            std::unique_ptr<Alarm> reclaim(static_cast<Alarm*>(uv_handle_get_data(handle)));
        }
    };
    struct CloseAlarm {
        void operator()(Alarm* alarm) const noexcept {
            auto* h = interop::uv_handle(static_cast<uv_timer_t*>(alarm));
            uv_handle_set_data(h, alarm);
            uv_close(h, Alarm::dispose);
        }
    };
    std::unique_ptr<Alarm, CloseAlarm> alarm;
    Socket socket;
    struct Pending {
        std::uint64_t serial, method, revision, fingerprint;
        Deadline deadline;
        std::optional<Bytes> bytes;
        std::size_t sent{};
        Done done;
        std::optional<ResponsePort> typed;
        void fail(Trouble error) noexcept {
            if (typed)
                (*typed)(error);
            else
                done(error);
        }
    };
    // Correlations are single-use. Removing one cannot move-assign over
    // another live continuation. At most 32 requests are admitted.
    std::list<Pending> pending;
    int disconnect_code{};
    std::uint64_t attachment{}, last{}, last_demand{};
    Demand demand;
    Watch(Socket peer, Demand listener) noexcept
        : uv_poll_t{}, socket(transfer::move(peer)), demand(transfer::move(listener)) {}
    Bytes inbound;
    std::size_t received{};
    static void dispose(uv_handle_t* handle) noexcept {
        std::unique_ptr<Watch> reclaim(static_cast<Watch*>(uv_handle_get_data(handle)));
    }
    void fail(int code, wire::errc protocol) noexcept {
        disconnect_code = code;
        uv_poll_stop(this);
        uv_timer_stop(alarm.get());
        socket.reset();
        auto batch = std::exchange(pending, {});
        for (auto call = batch.begin(); call != batch.end(); ++call)
            call->fail(Trouble{code, protocol, call->sent != 0});
    }
    void fail(int code) noexcept {
        return fail(code, wire::errc::transport_failed);
    }

    static void timeout(uv_timer_t* handle) noexcept {
        auto* self = static_cast<Watch*>(handle->data);
        // Untyped single-flight transports cannot correlate a late reply.
        if (!self->attachment)
            return self->fail(UV_ETIMEDOUT);
        const auto now = uv_now(self->loop);
        while (self->socket) {
            auto it = read_range::first(
                self->pending.begin(), self->pending.end(),
                [now](Pending const* c) { return c->deadline && *c->deadline <= now; });
            if (it == self->pending.end())
                break;
            auto done = it->done.take();
            auto typed = it->typed ? it->typed->take() : ResponsePort{};
            const bool submitted = it->sent != 0;
            // Finish any partial frame. Keep its bounded correlation slot until the
            // peer replies or disconnects. Drop only this callback, never its peers.
            if (submitted)
                it->deadline.reset();
            else
                self->pending.erase(it);
            Trouble error{UV_ETIMEDOUT, wire::errc::transport_failed, submitted};
            if (typed)
                typed(error);
            else
                done(error);
            // Completion can close the channel or enqueue another request.
        }
        if (self->socket) {
            if (int rc = self->arm())
                self->fail(rc);
        }
    }
    auto writable_request() noexcept {
        return read_range::first(pending.begin(), pending.end(),
                                 [](Pending const* c) { return c->bytes.has_value(); });
    }
    int arm() noexcept {
        if (pending.empty()) {
            uv_timer_stop(alarm.get());
            return demand ? uv_poll_start(this, UV_READABLE, pump) : uv_poll_stop(this);
        }
        Deadline at;
        for (auto call = pending.cbegin(); call != pending.cend(); ++call)
            if (call->deadline && (!at || *call->deadline < *at))
                at.emplace(*call->deadline);
        if (at) {
            auto now = uv_now(loop);
            if (int rc = uv_timer_start(alarm.get(), timeout, *at > now ? *at - now : 0, 0))
                return rc;
        } else
            uv_timer_stop(alarm.get());
        bool writable = writable_request() != pending.end();
        return uv_poll_start(this, UV_READABLE | (writable ? UV_WRITABLE : 0), pump);
    }
    static void pump(uv_poll_t* handle, int status, int events) noexcept {
        auto* self = static_cast<Watch*>(handle);
        if (status < 0)
            return self->fail(status);
        if (events & UV_WRITABLE) {
            auto it = self->writable_request();
            if (it != self->pending.end()) {
#ifdef MSG_NOSIGNAL
                constexpr int flags = MSG_NOSIGNAL;
#else
                constexpr int flags = 0;
#endif
                auto n = ::send(*self->socket, it->bytes->data() + it->sent,
                                it->bytes->size() - it->sent, flags);
                if (n > 0) {
                    it->sent += static_cast<size_t>(n);
                    if (it->sent == it->bytes->size()) {
                        it->bytes.reset();
                        if (int rc = self->arm())
                            return self->fail(rc);
                    }
                } else if (!n || (errno != EAGAIN && errno != EINTR && errno != EWOULDBLOCK))
                    return self->fail(n ? uv_translate_sys_error(errno) : UV_EPIPE);
            }
        }
        if (!(events & UV_READABLE))
            return;
        auto n = ::recv(*self->socket, self->inbound.data() + self->received,
                        self->inbound.size() - self->received, 0);
        if (n < 0 && (errno == EAGAIN || errno == EINTR || errno == EWOULDBLOCK))
            return;
        if (n <= 0)
            return self->fail(n ? uv_translate_sys_error(errno) : UV_EOF);
        self->received += static_cast<std::size_t>(n);
        if (self->received != self->inbound.size())
            return;
        if (self->received == rpc::header_size) {
            // Portal typed RPC v1 payload length is a little-endian u32 at 20.
            static_assert(rpc::header_size == 32 && rpc::protocol_version == 1);
            const auto size =
                wire::detail::little_endian_io<std::uint32_t>::load(self->inbound.data() + 20);
            if (size > limits.max_frame_bytes - rpc::header_size)
                return self->fail(UV_EMSGSIZE, wire::errc::limit_exceeded);
            if (size) {
                self->inbound.resize(rpc::header_size + size);
                return;
            }
        }
        rpc::envelope response;
        auto error =
            rpc::read_envelope(wire::view(self->inbound), rpc::response_magic, response, limits);
        if (error != wire::errc::ok) {
            if (!self->demand || self->inbound.size() > 256)
                return self->fail(UV_EPROTO, error);
            auto request = sidecar::decode(wire::view(self->inbound));
            if (!request || request.value.method != sidecar::Acquire::id ||
                request.value.attachment != self->attachment ||
                request.value.serial <= self->last_demand || request.value.body.empty())
                return self->fail(UV_EPROTO, wire::errc::invalid_value);
            self->last_demand = request.value.serial;
            self->received = 0;
            self->inbound.resize(rpc::header_size);
            self->demand(transfer::move(request).value);
            return;
        }
        std::uint64_t serial{};
        std::optional<sidecar::Receipt> receipt;
        if (self->attachment) {
            auto decoded = sidecar::read_reply(wire::view(self->inbound), response.method_id);
            if (!decoded || decoded.value.attachment != self->attachment)
                return self->fail(UV_EPROTO, wire::errc::invalid_value);
            serial = decoded.value.serial;
            receipt.emplace(transfer::move(decoded).value);
        }
        auto it = std::ranges::find(self->pending, serial, &Pending::serial);
        if (it == self->pending.end() || it->bytes || it->method != response.method_id ||
            it->revision != response.revision || it->fingerprint != response.fingerprint)
            return self->fail(UV_EPROTO, wire::errc::incompatible_schema);
        auto notify = it->done.take();
        auto typed = it->typed ? it->typed->take() : ResponsePort{};
        self->pending.erase(it);
        auto result = notify ? std::exchange(self->inbound, {}) : Bytes{};
        self->received = 0;
        self->inbound.resize(rpc::header_size);
        if (int rc = self->arm())
            self->fail(rc);
        if (typed)
            typed(*transfer::move(receipt));
        else if (notify)
            notify(transfer::move(result));
    }
};
class Channel final {
    struct Close {
        void operator()(Watch* watch) const noexcept {
            if (watch->socket)
                watch->fail(UV_ECANCELED);
            watch->alarm.reset();
            auto* h = interop::uv_handle(static_cast<uv_poll_t*>(watch));
            uv_handle_set_data(h, watch);
            uv_close(h, Watch::dispose);
        }
    };
    std::unique_ptr<Watch, Close> watch_;
    int enqueue(Bytes frame, std::uint64_t serial, Deadline deadline_ms, Done done,
                ResponsePort* typed) noexcept {
        if (!watch_ || !watch_->socket)
            return UV_ENOTCONN;
        if ((!done && !typed) || deadline_ms == 0)
            return UV_EINVAL;
        rpc::envelope e;
        if (rpc::read_envelope(wire::view(frame), rpc::request_magic, e, limits) != wire::errc::ok)
            return UV_EINVAL;
        auto now = uv_now(watch_->loop);
        if (deadline_ms) {
            if (*deadline_ms > UINT64_MAX - now)
                return UV_EINVAL;
            *deadline_ms += now;
        }
        watch_->pending.push_back({serial,
                                   e.method_id,
                                   e.revision,
                                   e.fingerprint,
                                   deadline_ms,
                                   transfer::move(frame),
                                   0,
                                   transfer::move(done),
                                   {}});
        if (int rc = watch_->arm()) {
            watch_->pending.pop_back();
            watch_->fail(rc);
            return rc;
        }
        if (typed)
            watch_->pending.back().typed.emplace(typed->take());
        return 0;
    }

  public:
    [[nodiscard]] int bind(uv_loop_t* loop, Socket socket, std::uint64_t attachment,
                           Demand demand) noexcept {
        if (!loop || !socket || watch_)
            return UV_EINVAL;
        auto watch = storage::try_owner<Watch>(transfer::move(socket), transfer::move(demand));
        auto alarm = storage::try_owner<Watch::Alarm>();
        if (!watch || !alarm)
            return UV_ENOMEM;
        if (int rc = uv_timer_init(loop, alarm.get()))
            return rc;
        watch->alarm.reset(alarm.release());
        if (int rc = uv_poll_init_socket(loop, watch.get(), *watch->socket))
            return rc;
        watch->inbound.resize(rpc::header_size);
        watch->attachment = attachment;
        watch_.reset(watch.release());
        uv_handle_set_data(interop::uv_handle(static_cast<uv_timer_t*>(watch_->alarm.get())),
                           watch_.get());
        return 0;
    }
    [[nodiscard]] int bind(uv_loop_t* loop, Socket socket, std::uint64_t attachment) noexcept {
        return bind(loop, transfer::move(socket), attachment, {});
    }
    [[nodiscard]] int bind(uv_loop_t* loop, Socket socket) noexcept {
        return bind(loop, transfer::move(socket), 0, {});
    }
    void close() noexcept {
        watch_.reset();
    }
    [[nodiscard]] int send(Bytes frame, std::uint64_t deadline_ms, Done done) noexcept {
        if (!watch_ || !watch_->socket)
            return UV_ENOTCONN;
        if (watch_->attachment || !watch_->pending.empty())
            return UV_EBUSY;
        return enqueue(transfer::move(frame), 0, deadline_ms, transfer::move(done), nullptr);
    }
    bool connected() const noexcept {
        return watch_ && watch_->socket;
    }
    int disconnect_code() const noexcept {
        return watch_ ? watch_->disconnect_code : UV_ENOTCONN;
    }
    std::size_t pending() const noexcept {
        return watch_ ? watch_->pending.size() : 0;
    }
    template <class M>
    std::uint64_t exchange(std::string body, Deadline deadline_ms,
                           ResponsePort completion) noexcept {
        auto rc = request<M>(transfer::move(body), deadline_ms, {}, &completion);
        if (rc) {
            completion(Trouble{
                rc, rc == UV_EMSGSIZE ? wire::errc::limit_exceeded : wire::errc::transport_failed,
                false});
            return 0;
        }
        return watch_->last;
    }
    template <class M>
    [[nodiscard]] int request(std::string body, Deadline deadline_ms, Done done) noexcept {
        return request<M>(transfer::move(body), deadline_ms, transfer::move(done), nullptr);
    }
    template <class M>
    [[nodiscard]] int request(std::string body, Deadline deadline_ms, Done done,
                              ResponsePort* typed) noexcept {
        if (!watch_ || !watch_->socket)
            return UV_ENOTCONN;
        if (!watch_->attachment)
            return UV_EINVAL;
        if (watch_->last == UINT64_MAX)
            return UV_EOVERFLOW;
        // Reserve four slots for settlement, cancellation and lifecycle traffic.
        if (watch_->pending.size() >= (M::id == sidecar::Invoke::id ? 28u : 32u))
            return UV_EBUSY;
        auto serial = ++watch_->last;
        Bytes frame;
        if (rpc::encode_request<M>(frame, limits, watch_->attachment, serial, body) !=
            wire::errc::ok)
            return UV_EMSGSIZE;
        return enqueue(transfer::move(frame), serial, deadline_ms, transfer::move(done), typed);
    }
};
}
