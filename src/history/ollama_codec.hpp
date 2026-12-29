#pragma once

#include "../include/pal_native/drain.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "../detail/json.hpp"
#include "pal_native/http_header.hpp"
#include "pal_native/utf8_validate.hpp"
#include <algorithm>
#include <limits>

namespace pal::native_v1::memory::ollama {
namespace json = ::pal::native_v1::detail::json;

struct Endpoint {
    std::string base_url, model, keep_alive;
    std::uint32_t timeout_ms;
};
enum class Error {
    invalid_configuration,
    invalid_input,
    http_status,
    invalid_json,
    missing_model,
    missing_digest,
    digest_mismatch,
    invalid_rows,
    invalid_dimension,
    invalid_number
};
struct Failure {
    Error code;
    unsigned status = 0;
};
template <class T> using Result = std::variant<T, Failure>;
struct Inventory {
    std::size_t installed = 0;
    bool available = false;
    std::string digest;
};
using Vectors = std::vector<std::vector<double>>;

// Only configured, URL-policy checked endpoints reach the codec. A digest
// pin belongs to the generation, never to the HTTP pool.
struct WireRequest {
    std::string method, url;
    std::vector<http::Header> headers;
    std::optional<std::string> body;
    std::uint32_t timeout_ms{};
};
inline Result<WireRequest> request(Endpoint endpoint,
                                   std::optional<std::vector<std::string>> inputs) noexcept {
    while (endpoint.base_url.ends_with('/'))
        endpoint.base_url.pop_back();
    if (endpoint.base_url.empty() || endpoint.model.empty() || !utf8::valid_utf8(endpoint.model) ||
        !utf8::valid_utf8(endpoint.keep_alive) || !endpoint.timeout_ms)
        return Failure{Error::invalid_configuration};
    WireRequest output;
    output.method.assign(inputs ? "POST" : "GET");
    output.url.assign(std::exchange(endpoint.base_url, {}) + (inputs ? "/api/embed" : "/api/tags"));
    output.timeout_ms = std::max(1000u, endpoint.timeout_ms);
    output.headers.push_back({"User-Agent", "PalV2/0.1"});
    if (!inputs)
        return output;
    if (inputs->empty())
        return Failure{Error::invalid_input};
    output.headers.push_back({"Content-Type", "application/json"});
    std::string body = R"({"model":)";
    json::append_quoted(&body, endpoint.model);
    body += R"(,"input":[)";
    bool comma = false;
    for (auto input = (*inputs).cbegin(); input != (*inputs).cend(); ++input) {
        if (!utf8::valid_utf8(*input))
            return Failure{Error::invalid_input};
        if (comma)
            body += ',';
        json::append_quoted(&body, *input);
        comma = true;
    }
    body += ']';
    if (!endpoint.keep_alive.empty()) {
        body += R"(,"keep_alive":)";
        json::append_quoted(&body, endpoint.keep_alive);
    }
    body += '}';
    output.body.emplace(transfer::move(body));
    return output;
}

namespace codec {
inline std::optional<json::JsonValue> take(json::JsonValue value, std::string_view name) noexcept {
    auto* object = std::get_if<json::JsonObject>(&value.content);
    if (!object)
        return {};
    std::optional<json::JsonValue> result;
    for (auto item = object->begin(); item != object->end(); ++item)
        if (item->first == name) {
            if (result)
                return {};
            result.emplace(std::exchange(item->second, {}));
        }
    return result;
}
inline std::string normalize(std::string value) noexcept {
    auto start = value.find_first_not_of(" \t\n\r");
    if (start == value.npos)
        return {};
    value.erase(0, start);
    value.erase(value.find_last_not_of(" \t\n\r") + 1);
    for (auto ch = value.begin(); ch != value.end(); ++ch)
        if (*ch >= 'A' && *ch <= 'Z')
            *ch += 'a' - 'A';
    return value;
}
inline Result<json::JsonArray> rows(unsigned status, std::string body,
                                    std::string_view key) noexcept {
    if (status < 200 || status >= 300)
        return Failure{Error::http_status, status};
    if (!utf8::valid_utf8(body))
        return Failure{Error::invalid_json, status};
    auto doc = json::JsonParser(body).document();
    if (!doc)
        return Failure{Error::invalid_json, status};
    auto member = take(*transfer::move(doc), key);
    if (member)
        if (auto* array = std::get_if<json::JsonArray>(&member->content))
            return std::exchange(*array, {});
    return Failure{Error::invalid_rows, status};
}
}
inline Result<Inventory> inventory(unsigned status, std::string body, std::string configured,
                                   std::optional<std::string> pin) noexcept {
    auto model = codec::normalize(transfer::move(configured));
    if (model.empty() || (pin && pin->empty()))
        return Failure{Error::invalid_configuration};
    auto parsed = codec::rows(status, transfer::move(body), "models");
    if (auto failure = std::get_if<Failure>(&parsed))
        return *failure;
    Inventory result;
    for (auto row : transfer::Drain{std::get<json::JsonArray>(transfer::move(parsed))}) {
        auto* object = std::get_if<json::JsonObject>(&row.content);
        if (!object)
            continue;
        std::string label, digest;
        bool named = false, hashed = false;
        for (auto entry = object->begin(); entry != object->end(); ++entry) {
            std::string_view key = entry->first;
            if (key != "name" && key != "digest")
                continue;
            auto* seen = &(key == "name" ? named : hashed);
            if (*seen)
                return Failure{Error::invalid_rows, status};
            *seen = true;
            if (auto* text = std::get_if<std::string>(&entry->second.content))
                (key == "name" ? label : digest).assign(std::exchange(*text, {}));
        }
        auto name = codec::normalize(transfer::move(label));
        if (name.empty())
            continue;
        ++result.installed;
        if (!result.available && (name == model || name == model + ":latest")) {
            result.available = true;
            result.digest.assign(transfer::move(digest));
        }
    }
    if (pin) {
        if (!result.available)
            return Failure{Error::missing_model, status};
        if (result.digest.empty())
            return Failure{Error::missing_digest, status};
        if (result.digest != *pin)
            return Failure{Error::digest_mismatch, status};
    }
    return result;
}
inline Result<Inventory> inventory(unsigned status, std::string body,
                                   std::string configured) noexcept {
    return inventory(status, transfer::move(body), transfer::move(configured), {});
}

inline Result<Vectors> vectors(unsigned status, std::string body, std::size_t count,
                               std::size_t dimension) noexcept {
    auto parsed = codec::rows(status, transfer::move(body), "embeddings");
    if (auto failure = std::get_if<Failure>(&parsed))
        return *failure;
    auto* rows = &std::get<json::JsonArray>(parsed);
    if (!count || rows->size() != count)
        return Failure{Error::invalid_rows, status};
    Vectors result;
    result.reserve(count);
    for (auto row = (*rows).begin(); row != (*rows).end(); ++row) {
        auto* items = std::get_if<json::JsonArray>(&row->content);
        if (!items || items->empty() || (dimension && items->size() != dimension))
            return Failure{Error::invalid_dimension, status};
        dimension = items->size();
        auto* vector = &result.emplace_back();
        vector->reserve(dimension);
        for (auto item = (*items).cbegin(); item != (*items).cend(); ++item) {
            double value;
            if (auto real = std::get_if<double>(&item->content))
                value = *real;
            else if (auto integer = std::get_if<std::int64_t>(&item->content))
                value = static_cast<double>(*integer);
            else
                return Failure{Error::invalid_number, status};
            if (!std::isfinite(value) || std::abs(value) > std::numeric_limits<float>::max())
                return Failure{Error::invalid_number, status};
            vector->push_back(value);
        }
    }
    return result;
}
}
