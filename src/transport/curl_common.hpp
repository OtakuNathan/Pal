#include "pal_native/http.hpp"
#pragma once
#include <curl/curl.h>
#include <algorithm>
#include <cstdint>
#include <memory>

#include <string>
#include <string_view>

namespace pal::native_v1::transport_detail {
inline bool token(std::string_view s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               std::string_view("!#$%&'*+-.^_`|~").find(c) != std::string_view::npos;
    });
}
inline bool clean(std::string_view s) {
    return s.find_first_of(std::string_view("\r\n\0", 3)) == s.npos;
}
inline std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
        s.remove_prefix(1);
    while (!s.empty() &&
           (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
        s.remove_suffix(1);
    return s;
}
inline bool same(std::string_view a, std::string_view b) {
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(), [](unsigned char x, unsigned char y) {
               return (x >= 'A' && x <= 'Z' ? x + 32 : x) == (y >= 'A' && y <= 'Z' ? y + 32 : y);
           });
}
// curl_slist_append copies each line. Retain the previous list on OOM
// and release it after curl has stopped borrowing its CURLOPT_HTTPHEADER.
class CurlHeaders {
    curl_slist* entries_ = nullptr;

  public:
    CurlHeaders() = default;
    CurlHeaders(CurlHeaders const&) = delete;
    CurlHeaders& operator=(CurlHeaders const&) = delete;
    ~CurlHeaders() {
        reset();
    }
    void reset() noexcept {
        curl_slist_free_all(std::exchange(entries_, nullptr));
    }
    curl_slist* get() const noexcept {
        return entries_;
    }
    bool build(std::span<http::Header const> rows) noexcept {
        for (auto it = rows.begin(); it != rows.end(); ++it) {
            auto* list = curl_slist_append(
                entries_, (it->name + (it->value.empty() ? ";" : ": " + it->value)).c_str());
            if (!list)
                return false;
            entries_ = list;
        }
        return true;
    }
};
inline bool valid_headers(std::span<http::Header const> headers, bool chunked = false) noexcept {
    for (auto it = headers.begin(); it != headers.end(); ++it) {
        if (!token(it->name) || !clean(it->value))
            return false;
        if (chunked && (same(it->name, "Content-Length") || same(it->name, "Transfer-Encoding")))
            return false;
    }
    return true;
}
inline bool valid_url(std::string const* s, bool websocket = false) {
    if (!clean(*s))
        return false;
    auto u = std::unique_ptr<CURLU, decltype(&curl_url_cleanup)>(curl_url(), curl_url_cleanup);
    if (!u || curl_url_set(u.get(), CURLUPART_URL, s->c_str(), CURLU_DISALLOW_USER) != CURLUE_OK)
        return false;
    char* p = nullptr;
    if (curl_url_get(u.get(), CURLUPART_SCHEME, &p, 0) != CURLUE_OK)
        return false;
    auto scheme = std::unique_ptr<char, decltype(&curl_free)>(p, curl_free);
    return (websocket ? (same(scheme.get(), "wss") || same(scheme.get(), "ws"))
                      : (same(scheme.get(), "https") || same(scheme.get(), "http"))) &&
           s->find('#') == s->npos;
}
inline CURLcode curl_init_status() noexcept {
    struct CurlGlobal {
        CURLcode status = curl_global_init(CURL_GLOBAL_DEFAULT);
        ~CurlGlobal() {
            if (status == CURLE_OK)
                curl_global_cleanup();
        }
    };
    static CurlGlobal global;
    return global.status;
}
class Utf8Stream {
    unsigned remaining_ = 0;
    std::uint32_t cp_ = 0, minimum_ = 0;

  public:
    bool append(std::string_view bytes) noexcept {
        for (char raw_byte : bytes) {
            auto c = static_cast<unsigned char>(raw_byte);
            if (!remaining_) {
                if (c < 0x80)
                    continue;
                if (c >= 0xc2 && c <= 0xdf) {
                    remaining_ = 1;
                    cp_ = c & 31;
                    minimum_ = 0x80;
                } else if (c >= 0xe0 && c <= 0xef) {
                    remaining_ = 2;
                    cp_ = c & 15;
                    minimum_ = 0x800;
                } else if (c >= 0xf0 && c <= 0xf4) {
                    remaining_ = 3;
                    cp_ = c & 7;
                    minimum_ = 0x10000;
                } else
                    return false;
            } else {
                if ((c & 0xc0) != 0x80)
                    return false;
                cp_ = (cp_ << 6) | (c & 63);
                if (!--remaining_ &&
                    (cp_ < minimum_ || (cp_ >= 0xd800 && cp_ <= 0xdfff) || cp_ > 0x10ffff))
                    return false;
            }
        }
        return true;
    }
    bool complete() const noexcept {
        return remaining_ == 0;
    }
};
inline bool utf8(std::string_view bytes) noexcept {
    Utf8Stream proof;
    return proof.append(bytes) && proof.complete();
}
}
