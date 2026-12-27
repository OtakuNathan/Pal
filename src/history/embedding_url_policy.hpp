#pragma once
#include "embedding_configuration.hpp"
#if defined(PAL_NATIVE_HTTP) || defined(PAL_NATIVE_EMBEDDING_PLAN) ||                              \
    defined(PAL_NATIVE_EMBEDDING_URL_VALIDATION)
#include <curl/curl.h>
#include <memory>
#endif

namespace pal::native_v1::memory::embedding_url_policy {
enum class Code { valid, invalid, unavailable };
#if defined(PAL_NATIVE_HTTP) || defined(PAL_NATIVE_EMBEDDING_PLAN) ||                              \
    defined(PAL_NATIVE_EMBEDDING_URL_VALIDATION)
// The library URL parser never performs network I/O.
inline bool http_url(std::string value) {
    if (value.find('\0') != value.npos)
        return false;
    std::unique_ptr<CURLU, decltype(&curl_url_cleanup)> url(curl_url(), curl_url_cleanup);
    if (!url ||
        curl_url_set(url.get(), CURLUPART_URL, value.c_str(), CURLU_DISALLOW_USER) != CURLUE_OK)
        return false;
    char* scheme = nullptr;
    auto code = curl_url_get(url.get(), CURLUPART_SCHEME, &scheme, 0);
    std::unique_ptr<char, decltype(&curl_free)> owned(scheme, curl_free);
    return code == CURLUE_OK && scheme &&
           (std::string_view(scheme) == "http" || std::string_view(scheme) == "https");
}
#endif
inline Code validate(embedding_configuration::Edits const* edits) {
    for (auto edit = (*edits).cbegin(); edit != (*edits).cend(); ++edit) {
        if (edit->field != config::EmbeddingField::remote_base_urls &&
            edit->field != config::EmbeddingField::local_base_url)
            continue;
#if defined(PAL_NATIVE_HTTP) || defined(PAL_NATIVE_EMBEDDING_PLAN) ||                              \
    defined(PAL_NATIVE_EMBEDDING_URL_VALIDATION)
        if (edit->field == config::EmbeddingField::remote_base_urls) {
            auto* urls = std::get_if<std::vector<std::string>>(&edit->value);
            if (!urls)
                return Code::invalid;
            for (auto url = (*urls).cbegin(); url != (*urls).cend(); ++url)
                if (!http_url(*url))
                    return Code::invalid;
        } else {
            auto* url = std::get_if<std::string>(&edit->value);
            if (!url || !http_url(*url))
                return Code::invalid;
        }
#else
        return Code::unavailable;
#endif
    }
    return Code::valid;
}
}
