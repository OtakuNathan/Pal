#pragma once
#include "shape_validation.hpp"
#include "wire_json.hpp"
#include <array>
#include <openssl/sha.h>

namespace pal::native_v1::model::shapes {
enum class CacheAffinityKind : std::uint8_t { none, key, session, key_session };
inline std::optional<CacheAffinityKind> cache_affinity_kind(ir::Json const& value) noexcept {
    if (value == "none")
        return CacheAffinityKind::none;
    if (value == "key")
        return CacheAffinityKind::key;
    if (value == "session")
        return CacheAffinityKind::session;
    if (value == "key_session")
        return CacheAffinityKind::key_session;
    return {};
}
inline bool cache_affinity_option(ir::Json const& value) noexcept {
    return value.is_object() && value.size() == 2 && value.contains("kind") &&
           cache_affinity_kind(value.at("kind")) && value.contains("profile") &&
           value.at("profile").is_string();
}
inline bool owns_cache_affinity(EndpointConfig const& config) noexcept {
    return config.model_options.contains("cache_affinity");
}
inline std::uint64_t protocol_control_count(ir::Json const& node, std::string_view key) noexcept {
    if (!node.is_object())
        return 0;
    std::uint64_t count = node.contains(key) ? 1 : 0;
    for (auto field : {"content", "output"}) {
        auto blocks = node.find(field);
        if (blocks != node.end() && blocks->is_array())
            for (auto const& block : *blocks)
                if (block.is_object() && block.contains(key))
                    ++count;
    }
    return count;
}
inline void strip_cache_control(ir::Json& node) {
    if (!node.is_object())
        return;
    node.erase("cache_control");
    node.erase("prompt_cache_breakpoint");
}
// Only protocol envelopes. Tool schemas, arguments and nested user data are
// never traversed. The cleanup is applied as a node is emitted, before sealing L.
inline void strip_cache_envelope(EndpointConfig const& config, ir::Json& node,
                                 bool compact_markers = false) {
    if ((!owns_cache_affinity(config) && !compact_markers) || !node.is_object())
        return;
    strip_cache_control(node);
    for (auto field : {"content", "output"}) {
        auto blocks = node.find(field);
        if (blocks != node.end() && blocks->is_array())
            for (auto& block : *blocks)
                strip_cache_control(block);
    }
}
inline ShapeStatus append_cache_affinity(EndpointConfig const& config, ir::Request const& request,
                                         ir::Json& body, CacheAffinityKind kind,
                                         std::string_view profile, std::string_view empty_scope) {
    if (kind == CacheAffinityKind::none)
        return {};
    // Deliberately synthesize only the small canonical identity, never the
    // prompt or replay JSON. Order is the sorted-key portable hash contract.
    ir::Json identity = ir::Json::object();
    if (!profile.empty())
        identity["cache_profile"] = profile;
    identity["endpoint"] = config.endpoint_id;
    identity["model"] = config.model_id;
    identity["scope"] =
        request.logical_scope_id.empty() ? empty_scope : std::string_view(request.logical_scope_id);
    identity["shape"] = config.shape.value;
    auto canonical = dump_wire(identity);
    if (auto* error = std::get_if<Failure>(&canonical))
        return std::move(*error);
    auto const& bytes = std::get<0>(canonical);
    std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
    if (!SHA256(reinterpret_cast<unsigned char const*>(bytes.data()), bytes.size(), digest.data()))
        return failure(FailureKind::unavailable, Extent::not_submitted,
                       "native cache affinity digest unavailable");
    std::string key = "pal-";
    key.reserve(52);
    constexpr char hex[] = "0123456789abcdef";
    for (std::size_t i = 0; i < 24; ++i) {
        key += hex[digest[i] >> 4];
        key += hex[digest[i] & 15];
    }
    if (kind == CacheAffinityKind::key || kind == CacheAffinityKind::key_session)
        body["prompt_cache_key"] = key;
    if (kind == CacheAffinityKind::session || kind == CacheAffinityKind::key_session)
        body["session_id"] = std::move(key);
    return {};
}
inline ShapeStatus apply_cache_affinity(EndpointConfig const& config, ir::Request const& request,
                                        ir::Json& body) {
    auto policy = config.model_options.find("cache_affinity");
    if (policy == config.model_options.end())
        return {};
    if (!cache_affinity_option(*policy))
        return unsupported_request("invalid automatic cache affinity");
    return append_cache_affinity(config, request, body, *cache_affinity_kind(policy->at("kind")),
                                 policy->at("profile").get_ref<std::string const&>(), "default");
}
}
