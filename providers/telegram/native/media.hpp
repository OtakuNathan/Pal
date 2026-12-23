#pragma once
#include "poll_owner.hpp"
#include "transport.hpp"
#include <openssl/evp.h>
namespace tg {
struct Media {
    static constexpr size_t limit = 12 * 1024 * 1024 - 1024;
    Json envelope;
    std::string request, caption, id, mime, path;
    std::string filename, contents, receipt;
    bool document{}, declared{};
    size_t maximum() const {
        return document ? 20 * 1024 * 1024 : limit;
    }
    uint64_t size{};
    unsigned retries{};
    Clock::time_point due{};
    bool wait(CURLcode code, long status) {
        bool transient = code == CURLE_OPERATION_TIMEDOUT || code == CURLE_COULDNT_CONNECT ||
                         code == CURLE_COULDNT_RESOLVE_HOST || code == CURLE_RECV_ERROR ||
                         code == CURLE_SEND_ERROR || code == CURLE_PARTIAL_FILE ||
                         code == CURLE_GOT_NOTHING || status == 502 || status == 503 ||
                         status == 504;
        if (!transient || retries >= 2)
            return false;
        due = Clock::now() + std::chrono::milliseconds(retries ? 1500 : 500);
        ++retries;
        return true;
    }
    bool locate(Json row) {
        if (!row.is_object() || row["ok"] != true || !row["result"].is_object())
            return false;
        auto& info = row["result"];
        auto actual = number(info["file_size"]);
        auto known = info["file_size"].is_number_unsigned();
        if (!known && (!info["file_size"].is_null() || !declared))
            return false;
        if (known && declared && actual != size)
            return false;
        if (actual)
            size = actual;
        path = text(info, "file_path");
        retries = 0;
        return (document || size) && size <= maximum() && !path.empty() && path.size() < 1024 &&
               path.front() != '/' && path.find("..") == path.npos &&
               path.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQR"
                                      "STUVWXYZ0123456789._-/") == path.npos;
    }
    bool encode(const std::string& bytes) {
        if (bytes.size() != size || !size || size > limit)
            return false;
        std::string data = "data:" + mime + ";base64,";
        auto prefix = data.size();
        data.resize(prefix + 4 * ((size + 2) / 3) + 1);
        auto n = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(data.data() + prefix),
                                 reinterpret_cast<const unsigned char*>(bytes.data()), int(size));
        if (n < 0 || prefix + n + 1 != data.size())
            return false;
        data.pop_back();
        auto parts = Json::array();
        if (!caption.empty())
            parts.push_back(Json::array({"text", caption}));
        parts.push_back(Json::array({"image", std::move(data), mime}));
        envelope["input"][3] = std::move(parts);
        return true;
    }
};
} // namespace tg
