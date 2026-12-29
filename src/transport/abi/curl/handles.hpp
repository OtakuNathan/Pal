#pragma once
#include <curl/curl.h>
#include <curl/websockets.h>
#include <optional>
#include <utility>

// libcurl declares both handles as void and its option accessors as varargs.
// Each setter fixes the option and its ABI type together. Callback registration
// binds the same receiver type at both ends. No handle or erased data escapes.
namespace pal::native_v1::transport_detail {
template <class Loop, class Receiver> class CurlMulti;

template <class Receiver> class CurlEasy final {
    template <class, class> friend class CurlMulti;
    CURL* handle_ = nullptr;
    template <auto Fn>
    static size_t bytes(char* ptr, size_t size, size_t count, void* data) noexcept {
        return Fn(ptr, size, count, static_cast<Receiver*>(data));
    }
    template <auto Fn> static int seek(void* data, curl_off_t offset, int origin) noexcept {
        return Fn(static_cast<Receiver*>(data), offset, origin);
    }
    template <auto Fn>
    static int progress(void* data, curl_off_t a, curl_off_t b, curl_off_t c,
                        curl_off_t d) noexcept {
        return Fn(static_cast<Receiver*>(data), a, b, c, d);
    }

  public:
    CurlEasy() = default;
    CurlEasy(CurlEasy const&) = delete;
    CurlEasy& operator=(CurlEasy const&) = delete;
    ~CurlEasy() {
        reset();
    }
    void reset() noexcept {
        if (handle_)
            curl_easy_cleanup(std::exchange(handle_, nullptr));
    }
    bool open() noexcept {
        if (handle_)
            return false;
        handle_ = curl_easy_init();
        return handle_ != nullptr;
    }
    explicit operator bool() const noexcept {
        return handle_ != nullptr;
    }
    bool connect_only(long v) noexcept {
        return curl_easy_setopt(handle_, CURLOPT_CONNECT_ONLY, v) == CURLE_OK;
    }
    bool followlocation(long v) noexcept {
        return curl_easy_setopt(handle_, CURLOPT_FOLLOWLOCATION, v) == CURLE_OK;
    }
    bool failonerror(long v) noexcept {
        return curl_easy_setopt(handle_, CURLOPT_FAILONERROR, v) == CURLE_OK;
    }
    bool ssl_verifypeer(long v) noexcept {
        return curl_easy_setopt(handle_, CURLOPT_SSL_VERIFYPEER, v) == CURLE_OK;
    }
    bool ssl_verifyhost(long v) noexcept {
        return curl_easy_setopt(handle_, CURLOPT_SSL_VERIFYHOST, v) == CURLE_OK;
    }
    bool nosignal(long v) noexcept {
        return curl_easy_setopt(handle_, CURLOPT_NOSIGNAL, v) == CURLE_OK;
    }
    bool suppress_connect_headers(long v) noexcept {
        return curl_easy_setopt(handle_, CURLOPT_SUPPRESS_CONNECT_HEADERS, v) == CURLE_OK;
    }
    bool timeout_ms(long v) noexcept {
        return curl_easy_setopt(handle_, CURLOPT_TIMEOUT_MS, v) == CURLE_OK;
    }
    bool connecttimeout_ms(long v) noexcept {
        return curl_easy_setopt(handle_, CURLOPT_CONNECTTIMEOUT_MS, v) == CURLE_OK;
    }
    bool noprogress(long v) noexcept {
        return curl_easy_setopt(handle_, CURLOPT_NOPROGRESS, v) == CURLE_OK;
    }
    bool nobody(long v) noexcept {
        return curl_easy_setopt(handle_, CURLOPT_NOBODY, v) == CURLE_OK;
    }
    bool post(long v) noexcept {
        return curl_easy_setopt(handle_, CURLOPT_POST, v) == CURLE_OK;
    }
    bool url(char const* v) noexcept {
        return curl_easy_setopt(handle_, CURLOPT_URL, v) == CURLE_OK;
    }
    bool customrequest(char const* v) noexcept {
        return curl_easy_setopt(handle_, CURLOPT_CUSTOMREQUEST, v) == CURLE_OK;
    }
    bool protocols_str(char const* v) noexcept {
        return curl_easy_setopt(handle_, CURLOPT_PROTOCOLS_STR, v) == CURLE_OK;
    }
    bool unix_socket_path(char const* v) noexcept {
        return curl_easy_setopt(handle_, CURLOPT_UNIX_SOCKET_PATH, v) == CURLE_OK;
    }
    bool cainfo(char const* v) noexcept {
        return curl_easy_setopt(handle_, CURLOPT_CAINFO, v) == CURLE_OK;
    }
    bool proxy(char const* v) noexcept {
        return curl_easy_setopt(handle_, CURLOPT_PROXY, v) == CURLE_OK;
    }
    bool postfields(char const* v) noexcept {
        return curl_easy_setopt(handle_, CURLOPT_POSTFIELDS, v) == CURLE_OK;
    }
    bool postfieldsize_large(curl_off_t v) noexcept {
        return curl_easy_setopt(handle_, CURLOPT_POSTFIELDSIZE_LARGE, v) == CURLE_OK;
    }
    bool httpheader(curl_slist* v) noexcept {
        return curl_easy_setopt(handle_, CURLOPT_HTTPHEADER, v) == CURLE_OK;
    }
    template <auto Header, auto Body> bool receive(Receiver* target) noexcept {
        return curl_easy_setopt(handle_, CURLOPT_PRIVATE, static_cast<void*>(target)) == CURLE_OK &&
               curl_easy_setopt(handle_, CURLOPT_HEADERFUNCTION, &bytes<Header>) == CURLE_OK &&
               curl_easy_setopt(handle_, CURLOPT_HEADERDATA, static_cast<void*>(target)) ==
                   CURLE_OK &&
               curl_easy_setopt(handle_, CURLOPT_WRITEFUNCTION, &bytes<Body>) == CURLE_OK &&
               curl_easy_setopt(handle_, CURLOPT_WRITEDATA, static_cast<void*>(target)) == CURLE_OK;
    }
    template <auto Progress> bool watch(Receiver* target) noexcept {
        return curl_easy_setopt(handle_, CURLOPT_XFERINFOFUNCTION, &progress<Progress>) ==
                   CURLE_OK &&
               curl_easy_setopt(handle_, CURLOPT_XFERINFODATA, static_cast<void*>(target)) ==
                   CURLE_OK;
    }
    template <auto Read, auto Seek> bool upload(Receiver* target) noexcept {
        return curl_easy_setopt(handle_, CURLOPT_READFUNCTION, &bytes<Read>) == CURLE_OK &&
               curl_easy_setopt(handle_, CURLOPT_READDATA, static_cast<void*>(target)) ==
                   CURLE_OK &&
               curl_easy_setopt(handle_, CURLOPT_SEEKFUNCTION, &seek<Seek>) == CURLE_OK &&
               curl_easy_setopt(handle_, CURLOPT_SEEKDATA, static_cast<void*>(target)) == CURLE_OK;
    }
    CURLcode resume() noexcept {
        return curl_easy_pause(handle_, CURLPAUSE_CONT);
    }
    CURLcode active_socket(curl_socket_t* result) noexcept {
        return curl_easy_getinfo(handle_, CURLINFO_ACTIVESOCKET, result);
    }
    CURLcode send(char const* start, size_t size, size_t* n, unsigned flags) noexcept {
        return curl_ws_send(handle_, start, size, n, 0, flags);
    }
    CURLcode read(char* start, size_t size, size_t* n, curl_ws_frame const** meta) noexcept {
        return curl_ws_recv(handle_, start, size, n, meta);
    }
};

template <class Loop, class Receiver> class CurlMulti final {
    CURLM* handle_ = nullptr;
    static int socket(CURL*, curl_socket_t fd, int what, void* data, void*) noexcept {
        return Loop::socket_cb(fd, what, static_cast<Loop*>(data));
    }
    static int timer(CURLM*, long ms, void* data) noexcept {
        return Loop::timer_cb(ms, static_cast<Loop*>(data));
    }

  public:
    CurlMulti() = default;
    CurlMulti(CurlMulti const&) = delete;
    CurlMulti& operator=(CurlMulti const&) = delete;
    ~CurlMulti() {
        reset();
    }
    void reset() noexcept {
        if (handle_)
            curl_multi_cleanup(std::exchange(handle_, nullptr));
    }
    bool open() noexcept {
        if (handle_)
            return false;
        handle_ = curl_multi_init();
        return handle_ != nullptr;
    }
    explicit operator bool() const noexcept {
        return handle_ != nullptr;
    }
    CURLMcode bind(Loop* loop) noexcept {
        auto rc = curl_multi_setopt(handle_, CURLMOPT_SOCKETFUNCTION, &socket);
        if (rc == CURLM_OK)
            rc = curl_multi_setopt(handle_, CURLMOPT_SOCKETDATA, static_cast<void*>(loop));
        if (rc == CURLM_OK)
            rc = curl_multi_setopt(handle_, CURLMOPT_TIMERFUNCTION, &timer);
        if (rc == CURLM_OK)
            rc = curl_multi_setopt(handle_, CURLMOPT_TIMERDATA, static_cast<void*>(loop));
        return rc;
    }
    CURLMcode pipelining(long v) noexcept {
        return curl_multi_setopt(handle_, CURLMOPT_PIPELINING, v);
    }
    CURLMcode max_connections(long v) noexcept {
        return curl_multi_setopt(handle_, CURLMOPT_MAX_TOTAL_CONNECTIONS, v);
    }
    CURLMcode add(CurlEasy<Receiver>* e) noexcept {
        return curl_multi_add_handle(handle_, e->handle_);
    }
    CURLMcode remove(CurlEasy<Receiver>* e) noexcept {
        return curl_multi_remove_handle(handle_, e->handle_);
    }
    CURLMcode action(curl_socket_t fd, int events, int* running) noexcept {
        return curl_multi_socket_action(handle_, fd, events, running);
    }
    struct Done {
        Receiver* receiver;
        CURLcode code;
    };
    std::optional<Done> next() noexcept {
        int left = 0;
        while (auto* msg = curl_multi_info_read(handle_, &left)) {
            if (msg->msg != CURLMSG_DONE)
                continue;
            char* data = nullptr;
            auto rc = curl_easy_getinfo(msg->easy_handle, CURLINFO_PRIVATE, &data);
            if (rc != CURLE_OK || !data)
                return Done{nullptr, rc == CURLE_OK ? CURLE_FAILED_INIT : rc};
            return Done{static_cast<Receiver*>(static_cast<void*>(data)), msg->data.result};
        }
        return {};
    }
};
}
