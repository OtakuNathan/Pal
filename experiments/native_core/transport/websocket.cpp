#if defined(PAL_NATIVE_REQUIRE_WEBSOCKET_NOEXCEPT) && defined(__cpp_exceptions)
#error "WebSocket transport must compile with exceptions disabled"
#endif
#include "pal_native/websocket.hpp"
#include "curl_common.hpp"
#include "websocket_phase.hpp"
#define SM_DEF "websocket_operation_phase.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "websocket_handle_phase.inc"
#include "jacquard/machine.hpp"
#include <curl/websockets.h>
#include <uv.h>
#include <array>
#include <atomic>
#include <charconv>
#include <limits>
#include <map>
#include <new>
#include <thread>
#include <utility>

namespace pal::native_v1::ws {
using namespace transport_detail;
using http::FailureKind;
struct OperationPhase final : jacquard::WebSocketOperationPhase::Machine<OperationPhase> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, OperationPhase&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
struct HandlePhase final : jacquard::WebSocketHandlePhase::Machine<HandlePhase> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, HandlePhase&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(OperationPhase::validate_rulebook());
static_assert(HandlePhase::validate_rulebook());
struct Connection::State {
    using Phase = phase_detail::ConnectionPhase::State;
    using Event = phase_detail::ConnectionPhase::Event;
    struct Poll {
        uv_poll_t handle{};
        State* owner;
        curl_socket_t fd;
    };
    uv_loop_t& loop;
    const std::thread::id owner = std::this_thread::get_id();
    Connect config;
    phase_detail::ConnectionPhase phase;
    OperationPhase operation;
    HandlePhase handle_phase;
    using OpState = OperationPhase::State;
    using OpEvent = OperationPhase::Event;
    using HState = HandlePhase::State;
    using HEvent = HandlePhase::Event;
    CURLM* multi = nullptr;
    CURL* easy = nullptr;
    curl_slist* headers = nullptr;
    bool added = false, wake_ready = false, timer_ready = false, deadline_ready = false;
    uv_async_t wake{};
    uv_timer_t timer{}, deadline{};
    std::map<curl_socket_t, Poll*> polls;
    std::size_t handles = 0;
    // A live port is resolved by its value identity on this owner alone.
    // The intrusive registry owns nothing and is revoked before shutdown.
    static inline std::atomic<std::uint64_t> next_identity{1};
    static inline thread_local State* live = nullptr;
    std::uint64_t identity = 0;
    State* linked = nullptr;
    std::unique_ptr<State> retired_owner;
    bool register_port() noexcept {
        auto id = next_identity.load(std::memory_order_relaxed);
        do {
            if (id == std::numeric_limits<std::uint64_t>::max())
                return false;
        } while (!next_identity.compare_exchange_weak(id, id + 1, std::memory_order_relaxed));
        identity = id;
        linked = live;
        live = this;
        return true;
    }
    void revoke_port() noexcept {
        if (!identity)
            return;
        auto cursor = &live;
        while (*cursor && *cursor != this)
            cursor = &(*cursor)->linked;
        if (*cursor != this)
            std::terminate();
        *cursor = linked;
        linked = nullptr;
        identity = 0;
    }
    static State* resolve(std::uint64_t id) noexcept {
        if (!id)
            return nullptr;
        for (auto current = live; current; current = current->linked)
            if (current->identity == id)
                return current;
        return nullptr;
    }
    static void retire(std::unique_ptr<State> state) noexcept {
        if (state->handles) {
            auto* address = state.get();
            address->retired_owner = std::move(state);
        }
    }
    curl_socket_t socket = CURL_SOCKET_BAD;
    ReceiverPin receiver;
    std::optional<Action> action;
    std::optional<Result> result;
    std::optional<Message> prefetched;
    std::optional<Result> terminal;
    std::optional<FailureKind> callback_failure;
    std::vector<http::Header> incoming;
    unsigned status = 0;
    std::size_t header_bytes = 0, sent = 0, send_chunk = 0;
    std::string rejection_body, assembled;
    std::optional<MessageKind> assembled_kind;
    explicit State(uv_loop_t& l, Connect c) : loop(l), config(std::move(c)) {}
    ~State() {
        if (easy || multi || headers || handles || retired_owner || identity || linked)
            std::terminate();
    }
    void notify() noexcept {
        if (wake_ready && !uv_is_closing(reinterpret_cast<uv_handle_t*>(&wake)))
            (void)uv_async_send(&wake);
    }
    bool on_owner() const noexcept {
        return owner == std::this_thread::get_id();
    }
    template <OpEvent E> void advance_operation() noexcept {
        if (!operation.template dispatch<E>())
            std::terminate();
    }
    template <HEvent E> void advance_handle() noexcept {
        if (!handle_phase.template dispatch<E>())
            std::terminate();
    }
    void own_handle() noexcept {
        if (handles == std::numeric_limits<std::size_t>::max())
            std::terminate();
        if (handles == 0)
            advance_handle<HEvent::Acquire>();
        else
            advance_handle<HEvent::Add>();
        ++handles;
    }
    std::unique_ptr<State> release_handle() noexcept {
        if (!handles)
            std::terminate();
        --handles;
        if (handles) {
            advance_handle<HEvent::CloseHandle>();
            return {};
        }
        advance_handle<HEvent::LastClose>();
        return std::move(retired_owner);
    }
    static void handle_closed(uv_handle_t* h) noexcept {
        auto& s = *static_cast<State*>(h->data);
        auto keep = s.release_handle();
    }
    static void poll_closed(uv_handle_t* h) noexcept {
        auto* p = static_cast<Poll*>(h->data);
        auto& s = *p->owner;
        delete p;
        auto keep = s.release_handle();
    }
    void remove_poll(curl_socket_t fd) noexcept {
        auto it = polls.find(fd);
        if (it == polls.end())
            return;
        auto* p = it->second;
        polls.erase(it);
        (void)uv_poll_stop(&p->handle);
        uv_close(reinterpret_cast<uv_handle_t*>(&p->handle), poll_closed);
    }
    bool watch(curl_socket_t fd, int events) noexcept {
        auto it = polls.find(fd);
        if (it == polls.end()) {
            auto p = std::unique_ptr<Poll>(new (std::nothrow) Poll());
            if (!p)
                return false;
            p->owner = this;
            p->fd = fd;
            auto [where, inserted] = polls.emplace(fd, p.get());
            if (!inserted)
                return false;
            if (uv_poll_init_socket(&loop, &p->handle, fd)) {
                polls.erase(where);
                return false;
            }
            p->handle.data = p.get();
            own_handle();
            (void)p.release();
            it = where;
        }
        return uv_poll_start(
                   &it->second->handle, events, [](uv_poll_t* h, int status, int ev) noexcept {
                       auto* p = static_cast<Poll*>(h->data);
                       auto& s = *p->owner;
                       if (s.phase.state() == Phase::Upgrading)
                           s.multi_action(p->fd, status < 0
                                                     ? CURL_CSELECT_ERR
                                                     : ((ev & UV_READABLE ? CURL_CSELECT_IN : 0) |
                                                        (ev & UV_WRITABLE ? CURL_CSELECT_OUT : 0)));
                       else if (s.phase.state() == Phase::Open) {
                           (void)uv_poll_stop(h);
                           if (status < 0)
                               s.fail(FailureKind::network, status);
                           else
                               s.notify();
                       }
                   }) == 0;
    }
    static int socket_cb(CURL*, curl_socket_t fd, int what, void* data, void*) noexcept {
        auto& s = *static_cast<State*>(data);
        if (what == CURL_POLL_REMOVE || what == CURL_POLL_NONE) {
            s.remove_poll(fd);
            return 0;
        }
        return s.watch(fd, (what == CURL_POLL_IN || what == CURL_POLL_INOUT ? UV_READABLE : 0) |
                               (what == CURL_POLL_OUT || what == CURL_POLL_INOUT ? UV_WRITABLE : 0))
                   ? 0
                   : -1;
    }
    static int timer_cb(CURLM*, long ms, void* data) noexcept {
        auto& s = *static_cast<State*>(data);
        if (ms < 0)
            return uv_timer_stop(&s.timer);
        return uv_timer_start(
            &s.timer,
            [](uv_timer_t* h) noexcept {
                static_cast<State*>(h->data)->multi_action(CURL_SOCKET_TIMEOUT, 0);
            },
            static_cast<std::uint64_t>(ms), 0);
    }
    std::optional<InitFailure> initialize() noexcept {
        if (auto status = curl_init_status(); status != CURLE_OK) {
            advance_handle<HEvent::Refuse>();
            return InitFailure{InitCode::curl_global, static_cast<int>(status)};
        }
        auto* info = curl_version_info(CURLVERSION_NOW);
        if (!info || !(info->features & CURL_VERSION_ASYNCHDNS) || !info->ssl_version ||
            !std::string_view(info->ssl_version).starts_with("OpenSSL/")) {
            advance_handle<HEvent::Refuse>();
            return InitFailure{InitCode::backend};
        }
        if (auto status = uv_async_init(
                &loop, &wake, [](uv_async_t* h) noexcept { static_cast<State*>(h->data)->pump(); });
            status) {
            advance_handle<HEvent::Refuse>();
            return InitFailure{InitCode::wake, status};
        }
        wake_ready = true;
        wake.data = this;
        own_handle();
        if (auto status = uv_timer_init(&loop, &timer); status) {
            close_handles();
            return InitFailure{InitCode::timer, status};
        }
        timer_ready = true;
        timer.data = this;
        own_handle();
        if (auto status = uv_timer_init(&loop, &deadline); status) {
            close_handles();
            return InitFailure{InitCode::deadline, status};
        }
        deadline_ready = true;
        deadline.data = this;
        own_handle();
        advance_handle<HEvent::Ready>();
        return {};
    }
    void close_handles() noexcept {
        if (handle_phase.state() == HState::Joined)
            return;
        if (handle_phase.state() == HState::Live) {
            if (operation.state() != OpState::Retired)
                std::terminate();
            advance_handle<HEvent::BeginClose>();
        } else if (handle_phase.state() == HState::Initializing)
            advance_handle<HEvent::BeginClose>();
        if (handle_phase.state() != HState::Draining)
            std::terminate();
        if (wake_ready && !uv_is_closing(reinterpret_cast<uv_handle_t*>(&wake)))
            uv_close(reinterpret_cast<uv_handle_t*>(&wake), handle_closed);
        if (timer_ready && !uv_is_closing(reinterpret_cast<uv_handle_t*>(&timer)))
            uv_close(reinterpret_cast<uv_handle_t*>(&timer), handle_closed);
        if (deadline_ready && !uv_is_closing(reinterpret_cast<uv_handle_t*>(&deadline)))
            uv_close(reinterpret_cast<uv_handle_t*>(&deadline), handle_closed);
    }
    [[nodiscard]] bool detach() noexcept {
        // The generated total relation closes admission before physical
        // detach effects. Do not re-enter dispatch from any I/O callback.
        const bool transitioned = phase.dispatch<Event::Detach>();
        while (!polls.empty())
            remove_poll(polls.begin()->first);
        if (timer_ready)
            (void)uv_timer_stop(&timer);
        if (deadline_ready)
            (void)uv_timer_stop(&deadline);
        if (added) {
            (void)curl_multi_remove_handle(multi, easy);
            added = false;
        }
        if (easy) {
            curl_easy_cleanup(easy);
            easy = nullptr;
        }
        if (multi) {
            curl_multi_cleanup(multi);
            multi = nullptr;
        }
        curl_slist_free_all(headers);
        headers = nullptr;
        socket = CURL_SOCKET_BAD;
        while (!polls.empty())
            remove_poll(polls.begin()->first);
        if (timer_ready)
            (void)uv_timer_stop(&timer);
        return transitioned;
    }
    void finish(Result value) noexcept {
        if (operation.state() != OpState::Reserved && operation.state() != OpState::Active)
            return;
        if (!receiver || result || !action)
            std::terminate();
        if (deadline_ready)
            (void)uv_timer_stop(&deadline);
        result.emplace(std::move(value));
        action.reset();
        advance_operation<OpEvent::Finish>();
        notify();
    }
    void fail(FailureKind kind, int code = 0) noexcept {
        auto extent =
            phase.state() == Phase::Open
                ? (action && std::holds_alternative<Send>(*action) ? Extent::send_uncertain
                                                                   : Extent::connected)
                : Extent::not_connected;
        Failure f{kind, extent, code};
        if (!detach())
            f.kind = FailureKind::internal;
        terminal = f;
        finish(f);
    }
    static size_t header_cb(char* ptr, size_t size, size_t count, void* data) noexcept {
        auto& s = *static_cast<State*>(data);
        if (size && count > std::numeric_limits<size_t>::max() / size)
            return 0;
        size_t n = size * count;
        if (n > 65536 - s.header_bytes) {
            s.callback_failure = FailureKind::limit;
            return 0;
        }
        s.header_bytes += n;
        auto line = trim(std::string_view(ptr, n));
        if (line.starts_with("HTTP/")) {
            auto p = line.find(' ');
            if (p == line.npos || line.size() < p + 4)
                return 0;
            auto rc = std::from_chars(line.data() + p + 1, line.data() + p + 4, s.status);
            if (rc.ec != std::errc{} || rc.ptr != line.data() + p + 4)
                return 0;
            s.incoming.clear();
            s.rejection_body.clear();
        } else if (!line.empty()) {
            auto colon = line.find(':');
            if (colon != line.npos)
                s.incoming.push_back({std::string(line.substr(0, colon)),
                                      std::string(trim(line.substr(colon + 1)))});
        }
        return n;
    }
    static size_t body_cb(char* ptr, size_t size, size_t count, void* data) noexcept {
        auto& s = *static_cast<State*>(data);
        if (size && count > std::numeric_limits<size_t>::max() / size)
            return 0;
        auto n = size * count;
        if (n > std::min<std::size_t>(s.config.max_message_bytes, 1024 * 1024) -
                    s.rejection_body.size()) {
            s.callback_failure = FailureKind::limit;
            return 0;
        }
        s.rejection_body.append(ptr, n);
        return n;
    }
    bool configure() {
        multi = curl_multi_init();
        easy = curl_easy_init();
        if (!multi || !easy)
            return false;
        for (auto const& h : config.headers) {
            auto line = h.name + (h.value.empty() ? ";" : ": " + h.value);
            auto* list = curl_slist_append(headers, line.c_str());
            if (!list)
                return false;
            headers = list;
        }
        auto set = [&](CURLoption op, auto value) {
            return curl_easy_setopt(easy, op, value) == CURLE_OK;
        };
        if (!set(CURLOPT_URL, config.url.c_str()) || !set(CURLOPT_CONNECT_ONLY, 2L) ||
            !set(CURLOPT_PROTOCOLS_STR, "ws,wss") || !set(CURLOPT_FOLLOWLOCATION, 0L) ||
            !set(CURLOPT_SSL_VERIFYPEER, 1L) || !set(CURLOPT_SSL_VERIFYHOST, 2L) ||
            !set(CURLOPT_NOSIGNAL, 1L) ||
            !set(CURLOPT_TIMEOUT_MS, static_cast<long>(config.timeout_ms)) ||
            !set(CURLOPT_SUPPRESS_CONNECT_HEADERS, 1L) || !set(CURLOPT_HTTPHEADER, headers) ||
            !set(CURLOPT_HEADERFUNCTION, header_cb) || !set(CURLOPT_HEADERDATA, this) ||
            !set(CURLOPT_WRITEFUNCTION, body_cb) || !set(CURLOPT_WRITEDATA, this))
            return false;
        if (config.ca_bundle && !set(CURLOPT_CAINFO, config.ca_bundle->c_str()))
            return false;
        if (config.proxy == http::ProxyPolicy::direct && !set(CURLOPT_PROXY, ""))
            return false;
        return curl_multi_setopt(multi, CURLMOPT_SOCKETFUNCTION, socket_cb) == CURLM_OK &&
               curl_multi_setopt(multi, CURLMOPT_SOCKETDATA, this) == CURLM_OK &&
               curl_multi_setopt(multi, CURLMOPT_TIMERFUNCTION, timer_cb) == CURLM_OK &&
               curl_multi_setopt(multi, CURLMOPT_TIMERDATA, this) == CURLM_OK;
    }
    void begin_open() noexcept {
        if (phase.state() != Phase::Fresh) {
            finish(Failure{FailureKind::invalid_request, Extent::not_connected});
            return;
        }
        if (!config.timeout_ms || !config.max_message_bytes || !valid_url(config.url, true) ||
            !std::all_of(config.headers.begin(), config.headers.end(),
                         [](auto const& h) { return token(h.name) && clean(h.value); })) {
            fail(FailureKind::invalid_request);
            return;
        }
        if (!phase.dispatch<Event::Begin>()) {
            fail(FailureKind::internal);
            return;
        }
        if (!configure()) {
            fail(FailureKind::unavailable);
            return;
        }
        if (curl_multi_add_handle(multi, easy) != CURLM_OK) {
            (void)curl_multi_remove_handle(multi, easy);
            fail(FailureKind::unavailable);
            return;
        }
        added = true;
    }
    void multi_action(curl_socket_t fd, int bits) noexcept {
        if (phase.state() != Phase::Upgrading)
            return;
        int running = 0;
        auto rc = curl_multi_socket_action(multi, fd, bits, &running);
        if (rc != CURLM_OK) {
            fail(FailureKind::network, static_cast<int>(rc));
            return;
        }
        int left = 0;
        while (auto* msg = curl_multi_info_read(multi, &left)) {
            if (msg->msg != CURLMSG_DONE)
                continue;
            auto code = msg->data.result;
            bool active_socket = false;
            if (code == CURLE_OK && status == 101)
                active_socket =
                    curl_easy_getinfo(easy, CURLINFO_ACTIVESOCKET, &socket) == CURLE_OK &&
                    socket != CURL_SOCKET_BAD;
            if (phase.dispatch(phase_detail::ConnectionPhase::UpgradeEvidence{
                    code == CURLE_OK, status, active_socket, added})) {
                // Keep the connect-only easy handle added to multi for its
                // entire connection lifetime. The handshake poll is retired.
                while (!polls.empty())
                    remove_poll(polls.begin()->first);
                (void)uv_timer_stop(&timer);
                finish(Opened{std::move(incoming)});
                return;
            }
            if (status >= 200 && status != 101 && !callback_failure) {
                auto rejected = Rejected{status, std::move(incoming), std::move(rejection_body),
                                         code == CURLE_OK};
                if (!detach())
                    finish(Failure{FailureKind::internal, Extent::not_connected});
                else
                    finish(std::move(rejected));
                return;
            }
            fail(callback_failure.value_or(code == CURLE_OPERATION_TIMEDOUT ? FailureKind::timeout
                                                                            : FailureKind::network),
                 static_cast<int>(code));
            return;
        }
    }
    bool set_deadline(std::uint32_t ms) noexcept {
        return ms && uv_timer_start(
                         &deadline,
                         [](uv_timer_t* h) noexcept {
                             static_cast<State*>(h->data)->fail(FailureKind::timeout);
                         },
                         ms, 0) == 0;
    }
    bool valid_send(Send const& send) const noexcept {
        if (!send.timeout_ms)
            return false;
        if (!send.chunks)
            return send.message.bytes.size() <= config.max_message_bytes &&
                   (send.message.kind != MessageKind::text || utf8(send.message.bytes));
        if (!send.message.bytes.empty() || send.chunks->chunks.empty())
            return false;
        std::size_t total = 0;
        Utf8Stream text;
        for (auto const& chunk : send.chunks->chunks) {
            if (!chunk || chunk.bytes().empty() ||
                chunk.bytes().size() > config.max_message_bytes - total)
                return false;
            total += chunk.bytes().size();
            if (send.message.kind == MessageKind::text) {
                if (chunk.utf8_proved()) {
                    // A complete sealed text fragment cannot consume a pending
                    // continuation byte; otherwise its proof avoids rescanning L.
                    if (!text.complete())
                        return false;
                } else if (!text.append(chunk.bytes()))
                    return false;
            }
        }
        return send.message.kind != MessageKind::text || text.complete();
    }
    void drive_send() noexcept {
        auto& send = std::get<Send>(*action);
        // Each sealed chunk is one fragment of the same message. libcurl owns
        // masking/framing; CURLWS_CONT is present on every nonfinal fragment.
        // Bound work per wake while releasing only fully consumed pins.
        for (unsigned batch = 0; batch < 8; ++batch) {
            auto flags = send.message.kind == MessageKind::text ? CURLWS_TEXT : CURLWS_BINARY;
            std::string_view bytes = send.message.bytes;
            if (send.chunks) {
                auto& chunks = send.chunks->chunks;
                if (send_chunk >= chunks.size() || !chunks[send_chunk]) {
                    fail(FailureKind::internal);
                    return;
                }
                bytes = chunks[send_chunk].bytes();
                if (send_chunk + 1 < chunks.size())
                    flags |= CURLWS_CONT;
            }
            if (sent > bytes.size()) {
                fail(FailureKind::internal);
                return;
            }
            std::size_t n = 0;
            auto rc = curl_ws_send(easy, bytes.data() + sent, bytes.size() - sent, &n, 0, flags);
            if (n > bytes.size() - sent) {
                fail(FailureKind::protocol);
                return;
            }
            sent += n;
            if (rc == CURLE_OK && sent == bytes.size()) {
                if (send.chunks) {
                    auto& chunks = send.chunks->chunks;
                    chunks[send_chunk++] = {};
                    sent = 0;
                    if (send_chunk < chunks.size())
                        continue;
                }
                finish(Sent{});
                notify();
                return;
            }
            if (rc != CURLE_OK && rc != CURLE_AGAIN) {
                fail(FailureKind::network, static_cast<int>(rc));
                return;
            }
            if (!watch(socket, UV_WRITABLE))
                fail(FailureKind::internal);
            return;
        }
        notify();
    }
    void peer_closed(std::string_view payload) noexcept {
        Closed value;
        if (payload.size() >= 2) {
            value.code = (static_cast<unsigned char>(payload[0]) << 8) |
                         static_cast<unsigned char>(payload[1]);
            value.reason = payload.substr(2);
            if (!utf8(value.reason)) {
                fail(FailureKind::protocol);
                return;
            }
        } else if (!payload.empty()) {
            fail(FailureKind::protocol);
            return;
        }
        // One nonblocking close echo. Detachment is the authoritative
        // local terminal even if the peer cannot receive the echo.
        size_t n = 0;
        (void)curl_ws_send(easy, payload.data(), payload.size(), &n, 0, CURLWS_CLOSE);
        if (!detach()) {
            fail(FailureKind::internal);
            return;
        }
        terminal.emplace(Closed{value.code, std::move(value.reason)});
        if (receiver && action && std::holds_alternative<Receive>(*action)) {
            finish(std::move(*terminal));
            terminal.reset();
        }
    }
    void drive_read() noexcept {
        if (prefetched)
            return;
        std::array<char, 16384> buffer;
        // Bound work per event-loop tick, including ping/pong traffic.
        for (unsigned i = 0; i < 8; ++i) {
            size_t n = 0;
            const curl_ws_frame* meta = nullptr;
            auto rc = curl_ws_recv(easy, buffer.data(), buffer.size(), &n, &meta);
            if (rc == CURLE_AGAIN) {
                if (!watch(socket, UV_READABLE))
                    fail(FailureKind::internal);
                return;
            }
            if (rc == CURLE_GOT_NOTHING) {
                if (!detach()) {
                    fail(FailureKind::internal);
                    return;
                }
                terminal.emplace(Closed{});
                if (receiver && action && std::holds_alternative<Receive>(*action))
                    finish(Closed{});
                return;
            }
            if (rc != CURLE_OK || !meta || n > buffer.size() || meta->bytesleft < 0) {
                fail(FailureKind::network, static_cast<int>(rc));
                return;
            }
            auto flags = meta->flags;
            bool frame_end = meta->bytesleft == 0;
            if (flags & CURLWS_CLOSE) {
                if (!frame_end || meta->offset != 0 || n > 125) {
                    fail(FailureKind::protocol);
                    return;
                }
                peer_closed({buffer.data(), n});
                return;
            }
            if (flags & (CURLWS_PING | CURLWS_PONG))
                continue; // libcurl handles automatic pong.
            auto kind = (flags & CURLWS_TEXT) ? MessageKind::text : MessageKind::binary;
            if (!(flags & (CURLWS_TEXT | CURLWS_BINARY)) ||
                (assembled_kind && *assembled_kind != kind)) {
                fail(FailureKind::protocol);
                return;
            }
            if (!assembled_kind)
                assembled_kind = kind;
            if (n > config.max_message_bytes - assembled.size() ||
                static_cast<std::uint64_t>(meta->bytesleft) >
                    config.max_message_bytes - assembled.size() - n) {
                fail(FailureKind::limit);
                return;
            }
            assembled.append(buffer.data(), n);
            if (frame_end && !(flags & CURLWS_CONT)) {
                if (kind == MessageKind::text && !utf8(assembled)) {
                    fail(FailureKind::protocol);
                    return;
                }
                Message m{kind, std::move(assembled)};
                assembled.clear();
                assembled_kind.reset();
                if (receiver && action && std::holds_alternative<Receive>(*action)) {
                    finish(std::move(m));
                    notify();
                } else
                    prefetched.emplace(std::move(m));
                return;
            }
        }
        notify();
    }
    void pump() noexcept {
        // Never deliver a receiver on libcurl's socket/header callback stack.
        if (operation.state() == OpState::Ready) {
            if (!result || !receiver || action)
                std::terminate();
            auto value = std::move(*result);
            result.reset();
            auto pin = std::move(receiver);
            receiver = {};
            advance_operation<OpEvent::Deliver>();
            // The frame remains owned during its resume, including reentrant
            // submission or destruction of the Connection wrapper.
            std::move(pin).resume(std::move(value));
        }
        if (phase.state() == Phase::Stopping) {
            if (operation.state() == OpState::Idle)
                advance_operation<OpEvent::Retire>();
            if (operation.state() == OpState::Retired)
                close_handles();
            else if (operation.state() == OpState::Ready)
                notify();
            else
                std::terminate();
            return;
        }
        if (operation.state() == OpState::Reserved) {
            if (!action || !receiver || result)
                std::terminate();
            advance_operation<OpEvent::Start>();
            if (std::holds_alternative<Open>(*action)) {
                begin_open();
                return;
            }
            if (std::holds_alternative<Probe>(*action)) {
                finish(Available{phase.state() == Phase::Open});
                notify();
                return;
            }
            if (phase.state() != Phase::Open) {
                if (terminal) {
                    finish(std::move(*terminal));
                    terminal.reset();
                } else
                    finish(Failure{FailureKind::closed, Extent::not_connected});
                return;
            }
            if (auto* s = std::get_if<Send>(&*action)) {
                if (!valid_send(*s)) {
                    finish(Failure{FailureKind::invalid_request, Extent::connected});
                    return;
                }
                sent = 0;
                send_chunk = 0;
                if (!set_deadline(s->timeout_ms)) {
                    fail(FailureKind::internal);
                    return;
                }
            } else if (auto* r = std::get_if<Receive>(&*action)) {
                if (prefetched) {
                    finish(std::move(*prefetched));
                    prefetched.reset();
                    notify();
                    return;
                }
                if (!r->timeout_ms) {
                    finish(Failure{FailureKind::invalid_request, Extent::connected});
                    return;
                }
                if (!set_deadline(r->timeout_ms)) {
                    fail(FailureKind::internal);
                    return;
                }
            }
        }
        if (phase.state() == Phase::Open) {
            if (action && std::holds_alternative<Send>(*action))
                drive_send();
            else if (!result)
                drive_read();
        }
    }
    void shutdown() noexcept {
        const bool was_open = phase.state() == Phase::Open;
        // The generated relation closes admission permanently. A repeated
        // Stop has no successor and is an idempotent shutdown request.
        if (!phase.dispatch<Event::Stop>())
            return;
        if (was_open && (!action || !std::holds_alternative<Send>(*action))) {
            size_t n = 0;
            const char bytes[] = {3, static_cast<char>(232)};
            (void)curl_ws_send(easy, bytes, sizeof(bytes), &n, 0, CURLWS_CLOSE);
        }
        const bool detached = detach();
        if (receiver && !result) {
            if (detached)
                finish(Cancelled{});
            else
                finish(Failure{FailureKind::internal, Extent::not_connected});
        }
        if (operation.state() == OpState::Ready)
            notify();
        else if (operation.state() == OpState::Idle) {
            advance_operation<OpEvent::Retire>();
            close_handles();
        } else if (operation.state() != OpState::Retired)
            std::terminate();
    }
};
Connection::Connection(std::unique_ptr<State> state) noexcept : state_(std::move(state)) {}
Connection::Creation Connection::create(uv_loop_t& loop, Connect config) noexcept {
    auto state = std::unique_ptr<State>(new (std::nothrow) State(loop, std::move(config)));
    if (!state)
        return InitFailure{InitCode::allocation};
    if (auto refused = state->initialize()) {
        State::retire(std::move(state));
        return *refused;
    }
    if (!state->register_port()) {
        state->shutdown();
        State::retire(std::move(state));
        return InitFailure{InitCode::capacity};
    }
    auto connection = std::unique_ptr<Connection>(new (std::nothrow) Connection(std::move(state)));
    if (!connection) {
        state->revoke_port();
        state->shutdown();
        State::retire(std::move(state));
        return InitFailure{InitCode::allocation};
    }
    return connection;
}
Connection::~Connection() {
    shutdown();
    State::retire(std::move(state_));
}
Connection::Port Connection::port() const noexcept {
    return Port(state_->identity, state_->owner);
}
Admission Connection::Port::submit(Action action, ReceiverPin receiver) const noexcept {
    if (owner_ != std::this_thread::get_id())
        return Admission::closed;
    auto* state = State::resolve(identity_);
    if (!state || state->phase.state() == State::Phase::Stopping)
        return Admission::closed;
    auto& s = *state;
    if (s.operation.state() != State::OpState::Idle)
        return Admission::busy;
    if (!receiver)
        return Admission::invalid;
    s.action.emplace(std::move(action));
    s.receiver = std::move(receiver);
    s.advance_operation<State::OpEvent::Reserve>();
    s.notify();
    return Admission::queued;
}
void Connection::shutdown() noexcept {
    if (!state_->on_owner())
        std::terminate();
    state_->revoke_port();
    state_->shutdown();
}
}
