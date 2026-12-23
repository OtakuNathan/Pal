#pragma once
#include "upload.hpp"
#include <cstdio>
#include <curl/curl.h>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
namespace tg {
using Json = nlohmann::json;
inline std::string text(const Json& row, const char* key) {
    if (!row.is_object())
        return {};
    auto i = row.find(key);
    return i != row.end() && i->is_string() ? i->get<std::string>() : std::string{};
}
inline uint64_t number(const Json& v) {
    return v.is_number_unsigned() ? v.get<uint64_t>() : 0;
}
inline Json parse(const std::string& s) {
    return Json::parse(s, nullptr, false);
}
struct Http {
    std::unique_ptr<CURLM, decltype(&curl_multi_cleanup)> multi{curl_multi_init(),
                                                                curl_multi_cleanup};
    curl_slist* headers = curl_slist_append(nullptr, "Content-Type: application/json");
    ~Http() {
        curl_slist_free_all(headers);
    }
};
class Request {
    std::unique_ptr<curl_mime, decltype(&curl_mime_free)> form{nullptr, curl_mime_free};
    CURL* handle{};
    bool multipart(Json data, const Upload& file) {
        std::string bytes;
        if (!file.pin(bytes))
            return false;
        form.reset(curl_mime_init(handle));
        if (!form)
            return false;
        if (!file.caption.empty())
            data["caption"] = file.caption;
        for (auto& [key, value] : data.items()) {
            auto part = curl_mime_addpart(form.get());
            auto content = value.is_string() ? value.get<std::string>() : value.dump();
            if (!part || curl_mime_name(part, key.c_str()) ||
                curl_mime_data(part, content.data(), content.size()))
                return false;
        }
        auto part = curl_mime_addpart(form.get());
        return part && !curl_mime_name(part, "document") &&
               !curl_mime_filename(part, file.name.c_str()) &&
               (file.mime.empty() || !curl_mime_type(part, file.mime.c_str())) &&
               !curl_mime_data(part, bytes.data(), bytes.size()) &&
               !curl_easy_setopt(handle, CURLOPT_MIMEPOST, form.get());
    }
    CURLM* multi{};
    std::string body, reply;
    static size_t write(char* p, size_t n, size_t m, void* ctx) noexcept {
        auto& s = static_cast<Request*>(ctx)->reply;
        if (!n || m > (20 * 1024 * 1024 - s.size()) / n)
            return 0;
        s.append(p, n * m);
        return n * m;
    }

  public:
    Request() = default;
    Request(const Request&) = delete;
    Request& operator=(const Request&) = delete;
    ~Request() {
        cancel();
    }
    bool active() const {
        return handle != nullptr;
    }
    bool owns(CURL* h) const {
        return h == handle;
    }
    void cancel() {
        if (handle) {
            if (multi)
                curl_multi_remove_handle(multi, handle);
            curl_easy_cleanup(handle);
            form.reset();
        }
        handle = nullptr;
        multi = nullptr;
    }
    bool start(Http& io, std::string url, Json data, long timeout, const Upload* upload = nullptr) {
        if (active() || !io.multi || !io.headers)
            return false;
        body = data.dump();
        reply.clear();
        handle = curl_easy_init();
        if (!handle)
            return false;
        if (curl_easy_setopt(handle, CURLOPT_URL, url.c_str()) ||
            curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L) ||
            (upload && !multipart(data, *upload)) ||
            (!upload && !data.is_null() &&
             curl_easy_setopt(handle, CURLOPT_POSTFIELDS, body.c_str())) ||
            (!upload && curl_easy_setopt(handle, CURLOPT_HTTPHEADER, io.headers)) ||
            curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT, std::min(10L, timeout)) ||
            curl_easy_setopt(handle, CURLOPT_TIMEOUT, timeout) ||
            curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, write) ||
            curl_easy_setopt(handle, CURLOPT_WRITEDATA, this) ||
            curl_multi_add_handle(io.multi.get(), handle) != CURLM_OK) {
            cancel();
            return false;
        }
        multi = io.multi.get();
        return true;
    }
    long status_code() const {
        long status{};
        curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &status);
        return status;
    }
    std::string take() {
        cancel();
        return std::move(reply);
    }
    Json result(CURLcode code) {
        long status{};
        curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &status);
        cancel();
        if (code != CURLE_OK || status != 200)
            std::fprintf(stderr, "telegram request failed curl=%d http=%ld\n", int(code), status);
        if (code != CURLE_OK)
            return nullptr;
        auto row = parse(reply);
        if (!row.is_object())
            return nullptr;
        if (status != 200)
            row["ok"] = false;
        return row;
    }
};
} // namespace tg
