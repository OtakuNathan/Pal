#pragma once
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
inline std::string normalize_url(std::string value) {
    value = text::strip(std::move(value));
    while (value.ends_with('/'))
        value.pop_back();
    if (!value.empty() && value.find("://") == value.npos)
        value = "http://" + value;
    return value;
}
// Legacy fingerprint uses Python's ASCII JSON array spelling and comma-space
// separators. These are configuration facts only; there is no provider I/O.
inline std::string python_array(Json value) {
    std::string result = "[";
    for (auto const& item : value) {
        if (result.size() != 1)
            result += ", ";
        result += item.is_array() ? python_array(item) : item.dump(-1, ' ', true);
    }
    return result + ']';
}
inline std::optional<std::string> digest(Json value) {
    if (ir::validate_wire_json(value))
        return {};
    auto bytes = python_array(std::move(value));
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
                     : std::move(config.embedding_ollama_model_name);
    std::optional<std::string> revision;
    if (!config.embedding_model_revision.empty())
        revision = std::move(config.embedding_model_revision);
    auto revision_json = revision ? Json(*revision) : Json(nullptr);
    auto processing = std::move(config.embedding_text_processing_version);
    auto local = detail::normalize_url(config.embedding_ollama_local_base_url.empty()
                                           ? "http://127.0.0.1:11434"
                                           : std::move(config.embedding_ollama_local_base_url));
    auto fingerprint =
        detail::digest(Json::array({local_id, model, local, revision_json, processing}));
    if (!fingerprint)
        return {};
    Json remote = Json::array();
    std::set<std::string, std::less<>> seen;
    for (auto& value : config.embedding_ollama_remote_base_urls) {
        auto url = detail::normalize_url(std::move(value));
        if (url.empty() || !seen.insert(url).second)
            continue;
        auto next = detail::digest(
            Json::array({"ollama_remote_embedding_" + std::to_string(remote.size() + 1), model,
                         std::move(url), revision_json, processing}));
        if (!next)
            return {};
        remote.push_back(std::move(*next));
    }
    if (!remote.empty()) {
        remote.push_back(std::move(*fingerprint));
        fingerprint = detail::digest(
            Json::array({local_id, model, revision_json, processing, std::move(remote)}));
        if (!fingerprint)
            return {};
    }
    return EmbeddingIdentity{std::string(local_id), std::move(model), std::move(revision),
                             std::move(processing), std::move(*fingerprint)};
}
}
