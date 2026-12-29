#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "l3_inventory_values.hpp"
#include "pal_native/json_values.hpp"
#include "pal_native/runtime_config.hpp"
#include "pal_native/text_trim.hpp"
#include <openssl/evp.h>
#include <set>

namespace pal::native_v1::memory::embedding_identity {
using Json = ir::Json;
namespace p = persistence;
using l3_inventory::EmbeddingIdentity;
namespace detail {
inline std::string normalize_url(std::string raw) {
    auto value = text::strip(transfer::move(raw));
    while (value.ends_with('/'))
        value.pop_back();
    if (!value.empty() && value.find("://") == value.npos)
        value.assign("http://" + value);
    return value;
}
// Legacy fingerprint uses Python's ASCII JSON array spelling and comma-space
// separators. These are configuration facts only; there is no provider I/O.
inline std::string python_array(Json value) {
    std::string result = "[";
    for (auto item = value.cbegin(); item != value.cend(); ++item) {
        if (result.size() != 1)
            result += ", ";
        result += item->is_array() ? python_array(*item) : item->dump(-1, ' ', true);
    }
    return result + ']';
}
inline std::optional<std::string> digest(Json value) {
    if (ir::validate_wire_json(&value))
        return {};
    auto bytes = python_array(transfer::move(value));
    p::Hash hash{};
    unsigned length = 0;
    if (EVP_Digest(bytes.data(), bytes.size(), hash.data(), &length, EVP_sha256(), nullptr) != 1 ||
        length != hash.size())
        return {};
    return p::hex(hash);
}
}
inline std::optional<EmbeddingIdentity> from_configuration(config::RuntimeConfig config) {
    constexpr std::string_view local_id = "ollama_local_embedding";
    auto model = config.embedding_ollama_model_name.empty()
                     ? "bge-m3"
                     : std::exchange(config.embedding_ollama_model_name, {});
    std::optional<std::string> revision;
    if (!config.embedding_model_revision.empty())
        revision.emplace(std::exchange(config.embedding_model_revision, {}));
    auto revision_json = revision ? Json(*revision) : Json(nullptr);
    auto processing = std::exchange(config.embedding_text_processing_version, {});
    auto local =
        detail::normalize_url(config.embedding_ollama_local_base_url.empty()
                                  ? "http://127.0.0.1:11434"
                                  : std::exchange(config.embedding_ollama_local_base_url, {}));
    auto fingerprint =
        detail::digest(Json::array({local_id, model, local, revision_json, processing}));
    if (!fingerprint)
        return {};
    Json remote = Json::array();
    std::set<std::string, std::less<>> seen;
    for (auto value = config.embedding_ollama_remote_base_urls.begin();
         value != config.embedding_ollama_remote_base_urls.end(); ++value) {
        auto url = detail::normalize_url(std::exchange(*value, {}));
        if (url.empty() || !seen.insert(url).second)
            continue;
        auto next = detail::digest(
            Json::array({"ollama_remote_embedding_" + std::to_string(remote.size() + 1), model,
                         transfer::move(url), revision_json, processing}));
        if (!next)
            return {};
        remote.push_back(*transfer::move(next));
    }
    if (!remote.empty()) {
        remote.push_back(std::exchange(*fingerprint, {}));
        auto combined = detail::digest(
            Json::array({local_id, model, revision_json, processing, transfer::move(remote)}));
        if (!combined)
            return {};
        fingerprint.emplace(*transfer::move(combined));
    }
    return EmbeddingIdentity{std::string(local_id), transfer::move(model), transfer::move(revision),
                             transfer::move(processing), *transfer::move(fingerprint)};
}
}
