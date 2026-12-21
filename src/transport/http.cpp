#if defined(PAL_NATIVE_REQUIRE_HTTP_NOEXCEPT) && defined(__cpp_exceptions)
#error "HTTP transport must compile with exceptions disabled"
#endif
#include "pal_native/http.hpp"
#include "sse.hpp"
#include "upload_cursor.hpp"
#include "curl_common.hpp"
#include <curl/curl.h>
#include <sys/un.h>
#include <uv.h>
#include <algorithm>
#include <charconv>
#include <cstdio>
#include <limits>
#include <map>
#include <new>
#define SM_DEF "http_pool_phase.inc"
#include "jacquard/machine.hpp"
#include <thread>
#include <utility>

namespace pal::native_v1::http {
namespace {
using namespace transport_detail;
bool terminal(Observation const& o) {
    return std::holds_alternative<End>(o) || std::holds_alternative<Cancelled>(o) ||
           std::holds_alternative<Failure>(o);
}
struct PoolMachine final : jacquard::HttpPoolPhase::Machine<PoolMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, PoolMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(PoolMachine::validate_rulebook());
[[noreturn]] void phase_invariant() noexcept {
    std::fputs("native HTTP pool lifecycle relation violated\n", stderr);
    std::terminate();
}

}

struct Pool::State {
    struct Transfer {
        State& owner;
        Request request;
        std::optional<detail::UploadCursor> upload;
        CURL* easy = nullptr;
        curl_slist* outgoing = nullptr;
        bool added = false, paused = false, received_head = false;
        std::optional<Head> head;
        std::optional<Observation> done;
        std::optional<FailureKind> callback_failure;
        unsigned status = 0;
        std::uint64_t last_activity = 0;
        curl_off_t uploaded = 0;
        std::vector<Header> incoming;
        std::size_t header_bytes = 0, seen = 0, offset = 0;
        ReceivedFraming framing = ReceivedFraming::bytes;
        std::string raw;
        detail::SseParser sse;
        ReceiverPin waiting;
        Transfer(State& o, Request r) noexcept
            : owner(o), request(std::move(r)), sse(request.max_event_bytes) {
            if (request.chunk_body) {
                upload.emplace(std::move(*request.chunk_body));
                request.chunk_body.reset();
            }
        }
        ~Transfer() {
            if (easy)
                curl_easy_cleanup(easy);
            curl_slist_free_all(outgoing);
        }
        bool watches_idle() const noexcept {
            return request.timeout_mode == TimeoutMode::network_inactivity && added && !paused &&
                   !done;
        }
        void touch() noexcept {
            last_activity = uv_now(&owner.loop);
        }
        SubmissionExtent extent() const noexcept {
            return received_head ? SubmissionExtent::headers_received : SubmissionExtent::unknown;
        }
    };
    struct Poll {
        uv_poll_t handle{};
        State* owner;
        curl_socket_t socket;
    };
    uv_loop_t& loop;
    const std::thread::id thread = std::this_thread::get_id();
    const std::size_t capacity;
    const std::optional<std::string> ca_bundle;
    const ProxyPolicy proxy;
    const std::optional<std::string> unix_socket;
    CURLM* multi = nullptr;
    uv_timer_t timer{}, idle_timer{};
    uv_async_t wake{};
    // The wrapper owns live state. If it leaves before the uv handle join,
    // transfer sole deletion authority to the last close callback.
    std::unique_ptr<State> retired_owner;
    std::map<std::uint64_t, std::unique_ptr<Transfer>> transfers;
    std::map<curl_socket_t, Poll*> polls;
    std::uint64_t next_id = 1;
    std::size_t handles = 0;
    PoolMachine phase;
    bool timer_ready = false, idle_timer_ready = false, wake_ready = false;
    explicit State(uv_loop_t& l, std::size_t c, std::optional<std::string> ca, ProxyPolicy p,
                   std::optional<std::string> socket)
        : loop(l), capacity(c), ca_bundle(std::move(ca)), proxy(p), unix_socket(std::move(socket)) {
    }
    ~State() {
        if (handles || retired_owner)
            phase_invariant();
        if (multi)
            curl_multi_cleanup(multi);
    }
    bool on_owner() const noexcept {
        return std::this_thread::get_id() == thread;
    }
    bool closing() const noexcept {
        return phase.state() == PoolMachine::State::Closing ||
               phase.state() == PoolMachine::State::Closed;
    }
    bool stopping() const noexcept {
        return phase.state() == PoolMachine::State::Stopping;
    }
    bool draining() const noexcept {
        return phase.state() == PoolMachine::State::Retired || stopping();
    }
    void notify() noexcept {
        if (wake_ready && !closing())
            (void)uv_async_send(&wake);
    }
    void handle_joined() noexcept {
        if (!handles)
            phase_invariant();
        if (--handles == 0) {
            if (!phase.dispatch<PoolMachine::Event::Joined>())
                phase_invariant();
            auto keep = std::move(retired_owner);
        }
    }
    void retire() noexcept {
        if (phase.state() == PoolMachine::State::Open &&
            !phase.dispatch<PoolMachine::Event::Retire>())
            phase_invariant();
        notify();
    }
    static void handle_closed(uv_handle_t* h) noexcept {
        auto* s = static_cast<State*>(h->data);
        s->handle_joined();
    }
    static void poll_closed(uv_handle_t* h) noexcept {
        auto* p = static_cast<Poll*>(h->data);
        auto* s = p->owner;
        delete p;
        s->handle_joined();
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
    static int socket_cb(CURL*, curl_socket_t fd, int what, void* data, void*) noexcept {
        auto& s = *static_cast<State*>(data);
        if (what == CURL_POLL_REMOVE || what == CURL_POLL_NONE) {
            s.remove_poll(fd);
            return 0;
        }
        auto i = s.polls.find(fd);
        if (i == s.polls.end()) {
            std::unique_ptr<Poll> p(new (std::nothrow) Poll());
            if (!p)
                return -1;
            p->owner = &s;
            p->socket = fd;
            auto [where, inserted] = s.polls.emplace(fd, p.get());
            if (!inserted)
                return -1;
            if (uv_poll_init_socket(&s.loop, &p->handle, fd)) {
                s.polls.erase(where);
                return -1;
            }
            p->handle.data = p.get();
            ++s.handles;
            (void)p.release();
            i = where;
        }
        int events = (what == CURL_POLL_IN || what == CURL_POLL_INOUT ? UV_READABLE : 0) |
                     (what == CURL_POLL_OUT || what == CURL_POLL_INOUT ? UV_WRITABLE : 0);
        return uv_poll_start(&i->second->handle, events,
                             [](uv_poll_t* h, int status, int ev) noexcept {
                                 auto* p = static_cast<Poll*>(h->data);
                                 p->owner->action(
                                     p->socket, status < 0
                                                    ? CURL_CSELECT_ERR
                                                    : ((ev & UV_READABLE ? CURL_CSELECT_IN : 0) |
                                                       (ev & UV_WRITABLE ? CURL_CSELECT_OUT : 0)));
                             })
                   ? -1
                   : 0;
    }
    static int timer_cb(CURLM*, long ms, void* data) noexcept {
        auto& s = *static_cast<State*>(data);
        if (ms < 0)
            return uv_timer_stop(&s.timer);
        return uv_timer_start(
            &s.timer,
            [](uv_timer_t* h) noexcept {
                static_cast<State*>(h->data)->action(CURL_SOCKET_TIMEOUT, 0);
            },
            static_cast<std::uint64_t>(ms), 0);
    }
    bool arm_idle() noexcept {
        if (closing())
            return true;
        auto const now = uv_now(&loop);
        std::optional<std::uint64_t> delay;
        for (auto const& [id, transfer] : transfers) {
            if (!transfer->watches_idle())
                continue;
            auto elapsed = now - transfer->last_activity;
            auto remaining = elapsed >= transfer->request.timeout_ms
                                 ? 0
                                 : transfer->request.timeout_ms - elapsed;
            delay = delay ? std::min(*delay, remaining) : remaining;
        }
        if (!delay)
            return uv_timer_stop(&idle_timer) == 0;
        return uv_timer_start(
                   &idle_timer,
                   [](uv_timer_t* h) noexcept { static_cast<State*>(h->data)->expire_idle(); },
                   *delay, 0) == 0;
    }
    void idle_timer_failure() noexcept {
        retire();
        for (auto& [id, transfer] : transfers)
            if (transfer->request.timeout_mode == TimeoutMode::network_inactivity &&
                transfer->added && !transfer->done)
                finish(*transfer, Failure{FailureKind::internal, transfer->extent()});
    }
    void expire_idle() noexcept {
        if (closing())
            return;
        auto const now = uv_now(&loop);
        for (auto& [id, transfer] : transfers)
            if (transfer->watches_idle() &&
                now - transfer->last_activity >= transfer->request.timeout_ms)
                finish(*transfer,
                       Failure{FailureKind::timeout, transfer->extent(), CURLE_OPERATION_TIMEDOUT});
        if (!arm_idle())
            idle_timer_failure();
    }
    static int progress_cb(void* data, curl_off_t, curl_off_t, curl_off_t,
                           curl_off_t uploaded) noexcept {
        auto& t = *static_cast<Transfer*>(data);
        if (uploaded > t.uploaded)
            t.touch();
        t.uploaded = uploaded;
        return 0;
    }
    PoolInitStatus initialize() noexcept {
        auto fail = [&](PoolInitStatus status) {
            close_handles();
            return status;
        };
        if (!capacity || capacity > static_cast<std::size_t>(std::numeric_limits<long>::max()))
            return fail({PoolInitCode::invalid_capacity});
        auto global = curl_init_status();
        if (global != CURLE_OK)
            return fail({PoolInitCode::curl_global, static_cast<int>(global)});
        auto* info = curl_version_info(CURLVERSION_NOW);
        if (!info || !(info->features & CURL_VERSION_ASYNCHDNS) || !info->ssl_version ||
            !std::string_view(info->ssl_version).starts_with("OpenSSL/"))
            return fail({PoolInitCode::backend});
        multi = curl_multi_init();
        if (!multi)
            return fail({PoolInitCode::multi});
        if (auto error = uv_timer_init(&loop, &timer); error)
            return fail({PoolInitCode::timer, error});
        timer_ready = true;
        timer.data = this;
        ++handles;
        if (auto error = uv_timer_init(&loop, &idle_timer); error)
            return fail({PoolInitCode::timer, error});
        idle_timer_ready = true;
        idle_timer.data = this;
        ++handles;
        if (auto error = uv_async_init(
                &loop, &wake, [](uv_async_t* h) noexcept { static_cast<State*>(h->data)->pump(); });
            error)
            return fail({PoolInitCode::wake, error});
        wake_ready = true;
        wake.data = this;
        ++handles;
        CURLMcode option = CURLM_OK;
        if ((option = curl_multi_setopt(multi, CURLMOPT_SOCKETFUNCTION, socket_cb)) != CURLM_OK ||
            (option = curl_multi_setopt(multi, CURLMOPT_SOCKETDATA, this)) != CURLM_OK ||
            (option = curl_multi_setopt(multi, CURLMOPT_TIMERFUNCTION, timer_cb)) != CURLM_OK ||
            (option = curl_multi_setopt(multi, CURLMOPT_TIMERDATA, this)) != CURLM_OK ||
            (option = curl_multi_setopt(multi, CURLMOPT_PIPELINING, CURLPIPE_NOTHING)) !=
                CURLM_OK ||
            (option = curl_multi_setopt(multi, CURLMOPT_MAX_TOTAL_CONNECTIONS,
                                        static_cast<long>(capacity))) != CURLM_OK)
            return fail({PoolInitCode::options, static_cast<int>(option)});
        if (!phase.dispatch<PoolMachine::Event::Ready>())
            phase_invariant();
        return {};
    }
    static size_t header_cb(char* ptr, size_t size, size_t count, void* data) noexcept {
        auto& t = *static_cast<Transfer*>(data);
        if (size && count > std::numeric_limits<size_t>::max() / size)
            return 0;
        size_t n = size * count;
        if (n && t.request.timeout_mode == TimeoutMode::network_inactivity)
            t.touch();
        if (n > 65536 - t.header_bytes) {
            t.callback_failure = FailureKind::limit;
            return 0;
        }
        t.header_bytes += n;
        auto line = trim(std::string_view(ptr, n));
        if (line.starts_with("HTTP/")) {
            auto pos = line.find(' ');
            if (pos == line.npos || line.size() < pos + 4) {
                t.callback_failure = FailureKind::protocol;
                return 0;
            }
            auto rc = std::from_chars(line.data() + pos + 1, line.data() + pos + 4, t.status);
            if (rc.ec != std::errc{} || rc.ptr != line.data() + pos + 4) {
                t.callback_failure = FailureKind::protocol;
                return 0;
            }
            t.incoming.clear();
        } else if (line.empty() && !t.received_head && t.status >= 200) {
            if (t.request.framing == Framing::auto_sse)
                for (auto const& h : t.incoming)
                    if (same(h.name, "content-type") &&
                        same(trim(std::string_view(h.value).substr(0, h.value.find(';'))),
                             "text/event-stream"))
                        t.framing = ReceivedFraming::sse;
            t.head.emplace(Head{t.status, std::move(t.incoming), t.framing});
            t.received_head = true;
            t.owner.notify();
        } else if (!line.empty() && !t.received_head) {
            auto colon = line.find(':');
            if (colon != line.npos)
                t.incoming.push_back({std::string(line.substr(0, colon)),
                                      std::string(trim(line.substr(colon + 1)))});
        }
        return n;
    }
    static size_t write_cb(char* ptr, size_t size, size_t count, void* data) noexcept {
        auto& t = *static_cast<Transfer*>(data);
        if (size && count > std::numeric_limits<size_t>::max() / size)
            return 0;
        size_t n = size * count;
        if (n && t.request.timeout_mode == TimeoutMode::network_inactivity)
            t.touch();
        if (!n)
            return 0;
        if (!t.raw.empty()) {
            t.paused = true;
            return CURL_WRITEFUNC_PAUSE;
        }
        if (n > t.request.max_response_bytes - t.seen) {
            t.callback_failure = FailureKind::limit;
            return CURL_WRITEFUNC_ERROR;
        }
        t.raw.assign(ptr, n);
        t.offset = 0;
        t.seen += n;
        t.owner.notify();
        return n;
    }
    static size_t read_cb(char* ptr, size_t size, size_t count, void* data) noexcept {
        auto& t = *static_cast<Transfer*>(data);
        if (!t.upload || (size && count > std::numeric_limits<size_t>::max() / size))
            return CURL_READFUNC_ABORT;
        return t.upload->read({ptr, size * count});
    }
    static int seek_cb(void* data, curl_off_t offset, int origin) noexcept {
        auto& t = *static_cast<Transfer*>(data);
        // Source prefixes can already have been released. Do not silently
        // resend a partially consumed upload if libcurl requests a rewind.
        return t.upload && !t.upload->consumed() && origin == SEEK_SET && offset == 0
                   ? CURL_SEEKFUNC_OK
                   : CURL_SEEKFUNC_FAIL;
    }
    bool configure(Transfer& t) {
        t.easy = curl_easy_init();
        if (!t.easy)
            return false;
        for (auto const& h : t.request.headers) {
            std::string line = h.name + (h.value.empty() ? ";" : ": " + h.value);
            auto* list = curl_slist_append(t.outgoing, line.c_str());
            if (!list)
                return false;
            t.outgoing = list;
        }
        auto set = [&](CURLoption opt, auto v) {
            return curl_easy_setopt(t.easy, opt, v) == CURLE_OK;
        };
        if (!set(CURLOPT_URL, t.request.url.c_str()) ||
            !set(CURLOPT_CUSTOMREQUEST, t.request.method.c_str()) ||
            !set(CURLOPT_PROTOCOLS_STR, "http,https") || !set(CURLOPT_FOLLOWLOCATION, 0L) ||
            !set(CURLOPT_FAILONERROR, 0L) || !set(CURLOPT_SSL_VERIFYPEER, 1L) ||
            !set(CURLOPT_SSL_VERIFYHOST, 2L) || !set(CURLOPT_NOSIGNAL, 1L) ||
            !set(CURLOPT_SUPPRESS_CONNECT_HEADERS, 1L) || !set(CURLOPT_HTTPHEADER, t.outgoing) ||
            !set(CURLOPT_HEADERFUNCTION, header_cb) || !set(CURLOPT_HEADERDATA, &t) ||
            !set(CURLOPT_WRITEFUNCTION, write_cb) || !set(CURLOPT_WRITEDATA, &t) ||
            !set(CURLOPT_PRIVATE, &t))
            return false;
        // The file replaces every URL's host; the URL keeps its scheme, path and query.
        if (unix_socket && !set(CURLOPT_UNIX_SOCKET_PATH, unix_socket->c_str()))
            return false;
        if (t.request.timeout_mode == TimeoutMode::total) {
            if (!set(CURLOPT_TIMEOUT_MS, static_cast<long>(t.request.timeout_ms)))
                return false;
        } else if (!set(CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(t.request.timeout_ms)) ||
                   !set(CURLOPT_NOPROGRESS, 0L) || !set(CURLOPT_XFERINFOFUNCTION, progress_cb) ||
                   !set(CURLOPT_XFERINFODATA, &t))
            return false;
        if (ca_bundle && !set(CURLOPT_CAINFO, ca_bundle->c_str()))
            return false;
        if (proxy == ProxyPolicy::direct && !set(CURLOPT_PROXY, ""))
            return false;
        if (t.request.method == "HEAD" && !set(CURLOPT_NOBODY, 1L))
            return false;
        if (t.request.body &&
            (!set(CURLOPT_POSTFIELDS, t.request.body->data()) ||
             !set(CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(t.request.body->size()))))
            return false;
        if (t.upload &&
            (!set(CURLOPT_POST, 1L) ||
             !set(CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(t.upload->size())) ||
             !set(CURLOPT_READFUNCTION, read_cb) || !set(CURLOPT_READDATA, &t) ||
             !set(CURLOPT_SEEKFUNCTION, seek_cb) || !set(CURLOPT_SEEKDATA, &t)))
            return false;
        return true;
    }
    Admission submit(Request r) noexcept {
        if (!on_owner() || phase.state() != PoolMachine::State::Open)
            return Failure{FailureKind::closed, SubmissionExtent::not_connected};
        if (transfers.size() >= capacity || next_id == 0)
            return Failure{FailureKind::unavailable, SubmissionExtent::not_connected};
        if (!token(r.method) || !valid_url(r.url) || !r.timeout_ms || !r.max_response_bytes ||
            !r.max_event_bytes ||
            (r.timeout_mode != TimeoutMode::total &&
             r.timeout_mode != TimeoutMode::network_inactivity) ||
            (r.body &&
             r.body->size() > static_cast<std::size_t>(std::numeric_limits<curl_off_t>::max())) ||
            (r.chunk_body && (r.body || same(r.method, "HEAD") ||
                              std::any_of(r.headers.begin(), r.headers.end(),
                                          [](Header const& h) {
                                              return same(h.name, "Content-Length") ||
                                                     same(h.name, "Transfer-Encoding");
                                          }))) ||
            (unix_socket && r.url.starts_with("https://")) ||
            !std::all_of(r.headers.begin(), r.headers.end(),
                         [](Header const& h) { return token(h.name) && clean(h.value); }))
            return Failure{FailureKind::invalid_request, SubmissionExtent::not_connected};
        r.max_event_bytes = std::min(r.max_event_bytes, r.max_response_bytes);
        std::unique_ptr<Transfer> t(new (std::nothrow) Transfer(*this, std::move(r)));
        if (!t)
            return Failure{FailureKind::unavailable, SubmissionExtent::not_connected};
        if (t->upload && t->upload->status() != detail::UploadCode::ok)
            return Failure{FailureKind::invalid_request, SubmissionExtent::not_connected};
        if (t->upload &&
            t->upload->size() > static_cast<std::size_t>(std::numeric_limits<curl_off_t>::max()))
            return Failure{FailureKind::invalid_request, SubmissionExtent::not_connected};
        if (!configure(*t))
            return Failure{FailureKind::unavailable, SubmissionExtent::not_connected};
        const auto id = next_id++;
        auto [it, ok] = transfers.emplace(id, std::move(t));
        if (!ok)
            return Failure{FailureKind::internal, SubmissionExtent::not_connected};
        auto& tr = *it->second;
        if (curl_multi_add_handle(multi, tr.easy) != CURLM_OK) {
            (void)curl_multi_remove_handle(multi, tr.easy);
            transfers.erase(it);
            return Failure{FailureKind::unavailable, SubmissionExtent::not_connected};
        }
        tr.added = true;
        if (tr.request.timeout_mode == TimeoutMode::network_inactivity) {
            tr.touch();
            if (!arm_idle()) {
                detach(tr);
                transfers.erase(it);
                idle_timer_failure();
                return Failure{FailureKind::unavailable, SubmissionExtent::not_connected};
            }
        }
        return RequestId{id};
    }
    void detach(Transfer& t) noexcept {
        if (t.added) {
            (void)curl_multi_remove_handle(multi, t.easy);
            t.added = false;
        }
        // The lower request cannot borrow any more source storage once the
        // easy handle is detached. Unread refs are released on both paths.
        t.upload.reset();
    }
    void finish(Transfer& t, Observation result) noexcept {
        if (t.done)
            return;
        detach(t);
        t.done.emplace(std::move(result));
        notify();
    }
    void action(curl_socket_t fd, int bits) noexcept {
        if (closing())
            return;
        int running = 0;
        auto rc = curl_multi_socket_action(multi, fd, bits, &running);
        if (rc != CURLM_OK) {
            retire();
            for (auto& [id, t] : transfers)
                finish(*t, Failure{FailureKind::network, t->extent(), static_cast<int>(rc)});
            return;
        }
        int left = 0;
        while (auto* msg = curl_multi_info_read(multi, &left)) {
            if (msg->msg != CURLMSG_DONE)
                continue;
            Transfer* t = nullptr;
            (void)curl_easy_getinfo(msg->easy_handle, CURLINFO_PRIVATE, &t);
            if (!t || t->done)
                continue;
            auto code = msg->data.result;
            if (code == CURLE_OK && t->received_head)
                finish(*t, End{});
            else {
                auto extent = t->extent();
                if (!t->received_head &&
                    (code == CURLE_COULDNT_CONNECT || code == CURLE_COULDNT_RESOLVE_HOST ||
                     code == CURLE_COULDNT_RESOLVE_PROXY))
                    extent = SubmissionExtent::not_connected;
                finish(*t, Failure{t->callback_failure.value_or(
                                       code == CURLE_OPERATION_TIMEDOUT ? FailureKind::timeout
                                       : code == CURLE_OK               ? FailureKind::protocol
                                                                        : FailureKind::network),
                                   extent, static_cast<int>(code)});
            }
        }
    }
    std::optional<Observation> observation(Transfer& t) noexcept {
        if (t.head) {
            auto h = std::move(*t.head);
            t.head.reset();
            return h;
        }
        if (!t.raw.empty()) {
            if (t.framing == ReceivedFraming::bytes) {
                auto bytes = std::move(t.raw);
                t.raw.clear();
                t.offset = 0;
                return Chunk{std::move(bytes)};
            }
            while (t.offset < t.raw.size()) {
                auto parsed = t.sse.push(t.raw[t.offset++]);
                if (parsed.code != detail::SseCode::ok) {
                    t.raw.clear();
                    t.offset = 0;
                    t.done.reset();
                    finish(t, Failure{parsed.code == detail::SseCode::limit ? FailureKind::limit
                                                                            : FailureKind::protocol,
                                      t.extent()});
                    return std::move(*t.done);
                }
                if (parsed.event) {
                    if (t.offset == t.raw.size()) {
                        t.raw.clear();
                        t.offset = 0;
                    }
                    return std::move(*parsed.event);
                }
            }
            t.raw.clear();
            t.offset = 0;
            return Activity{};
        }
        if (t.done)
            return std::move(*t.done);
        return {};
    }
    void pump() noexcept {
        if (closing())
            return;
        // Walk by numeric identity: a resume may enqueue, cancel or retire.
        // Resume at most once per transfer on each tick.
        for (auto it = transfers.begin(); it != transfers.end();) {
            auto id = it->first;
            auto& t = *it->second;
            if (t.waiting) {
                auto value = observation(t);
                if (value) {
                    auto receiver = std::move(t.waiting);
                    t.waiting = {};
                    bool end = terminal(*value);
                    if (end)
                        transfers.erase(it);
                    std::move(receiver).resume(std::move(*value));
                    if (!end)
                        notify();
                }
            }
            it = transfers.upper_bound(id);
        }
        bool resumed_idle = false;
        for (auto& [id, t] : transfers) {
            if (t->paused && t->raw.empty() && t->added) {
                t->paused = false;
                if (t->request.timeout_mode == TimeoutMode::network_inactivity) {
                    t->touch();
                    resumed_idle = true;
                }
                auto code = curl_easy_pause(t->easy, CURLPAUSE_CONT);
                if (code != CURLE_OK)
                    finish(*t, Failure{FailureKind::network, t->extent(), static_cast<int>(code)});
            }
        }
        if (resumed_idle && !arm_idle())
            idle_timer_failure();
        if (stopping()) {
            for (auto it = transfers.begin(); it != transfers.end();) {
                if (it->second->waiting) {
                    ++it;
                    continue;
                }
                it = transfers.erase(it);
            }
        }
        if (draining() && transfers.empty())
            close_handles();
    }
    void close_handles() noexcept {
        if (closing())
            return;
        if (!phase.dispatch<PoolMachine::Event::CloseHandles>())
            phase_invariant();
        if (multi) {
            curl_multi_cleanup(multi);
            multi = nullptr;
        }
        while (!polls.empty())
            remove_poll(polls.begin()->first);
        if (timer_ready) {
            (void)uv_timer_stop(&timer);
            uv_close(reinterpret_cast<uv_handle_t*>(&timer), handle_closed);
        }
        if (idle_timer_ready) {
            (void)uv_timer_stop(&idle_timer);
            uv_close(reinterpret_cast<uv_handle_t*>(&idle_timer), handle_closed);
        }
        if (wake_ready)
            uv_close(reinterpret_cast<uv_handle_t*>(&wake), handle_closed);
        if (!handles) {
            if (!phase.dispatch<PoolMachine::Event::Joined>())
                phase_invariant();
            auto keep = std::move(retired_owner);
        }
    }
    void cancel_transfer(Transfer& t) noexcept {
        // A physical terminal already observed by libcurl wins. Early close
        // may discard unread bytes but cannot invent a different outcome.
        detach(t);
        t.head.reset();
        t.raw.clear();
        if (!t.done)
            t.done.emplace(Cancelled{});
        notify();
    }
};

Pool::Pool(std::unique_ptr<State> state) noexcept : state_(std::move(state)) {}
PoolInit Pool::create(uv_loop_t& loop, std::size_t capacity, std::optional<std::string> ca,
                      ProxyPolicy proxy, std::optional<std::string> socket) noexcept {
    // A socket address holds a fixed-length C array: a relative or oversized path could not be dialed.
    if (socket &&
        (socket->empty() || socket->front() != '/' ||
         socket->size() >= sizeof(sockaddr_un::sun_path) || socket->find('\0') != socket->npos))
        return {{PoolInitCode::socket}};
    auto state = std::unique_ptr<State>(
        new (std::nothrow) State(loop, capacity, std::move(ca), proxy, std::move(socket)));
    if (!state)
        return {{PoolInitCode::allocation}};
    std::unique_ptr<Pool> pool(new (std::nothrow) Pool(std::move(state)));
    if (!pool)
        return {{PoolInitCode::allocation}};
    auto status = pool->state_->initialize();
    if (!status)
        return {status};
    return {{}, std::move(pool)};
}
Pool::~Pool() {
    shutdown();
    if (state_->handles) {
        // uv_close is deferred; the exact last handle receipt destroys state.
        auto* retiring = state_.get();
        retiring->retired_owner = std::move(state_);
    }
}
UploadChunk Pool::seal_upload_chunk(std::string bytes) {
    return UploadChunk(std::make_shared<const std::string>(std::move(bytes)));
}
UploadChunk Pool::seal_upload_text_chunk(std::string bytes) {
    if (!transport_detail::utf8(bytes))
        return {};
    return UploadChunk(std::make_shared<const std::string>(std::move(bytes)), true);
}
Admission Pool::submit(Request r) noexcept {
    return state_->submit(std::move(r));
}
NextAdmission Pool::next(RequestId id, ReceiverPin receiver) noexcept {
    auto& s = *state_;
    if (!s.on_owner() || s.stopping() || s.closing())
        return NextAdmission::closed;
    auto it = s.transfers.find(id.value);
    if (it == s.transfers.end() || !receiver)
        return NextAdmission::unknown;
    if (it->second->waiting)
        return NextAdmission::busy;
    it->second->waiting = std::move(receiver);
    s.notify();
    return NextAdmission::queued;
}
bool Pool::cancel(RequestId id) noexcept {
    auto& s = *state_;
    if (!s.on_owner())
        return false;
    auto it = s.transfers.find(id.value);
    if (it == s.transfers.end())
        return false;
    s.cancel_transfer(*it->second);
    return true;
}
void Pool::retire() noexcept {
    if (!state_->on_owner())
        std::terminate();
    state_->retire();
}
void Pool::shutdown() noexcept {
    auto& s = *state_;
    if (!s.on_owner())
        std::terminate();
    if (s.stopping() || s.closing())
        return;
    if (!s.phase.dispatch<PoolMachine::Event::Stop>())
        phase_invariant();
    for (auto& [id, t] : s.transfers)
        s.cancel_transfer(*t);
    s.notify();
}
bool Pool::closed() const noexcept {
    return state_->on_owner() && state_->phase.state() == PoolMachine::State::Closed;
}
} // namespace pal::native_v1::http
