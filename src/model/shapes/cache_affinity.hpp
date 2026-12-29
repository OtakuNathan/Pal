#pragma once
#include "pal_native/interop/octets/character.hpp"
#include "../../include/pal_native/json_write.hpp"
#include "../../include/pal_native/transfer.hpp"
#include "shape_validation.hpp"
#include "wire_json.hpp"
#include <array>
#include <openssl/sha.h>

namespace pal::native_v1::model::shapes {
enum class CacheAffinityKind : std::uint8_t { none, key, session, key_session };
inline std::optional<CacheAffinityKind> cache_affinity_kind(ir::Json const* value) noexcept {
    if (*value == "none")
        return CacheAffinityKind::none;
    if (*value == "key")
        return CacheAffinityKind::key;
    if (*value == "session")
        return CacheAffinityKind::session;
    if (*value == "key_session")
        return CacheAffinityKind::key_session;
    return {};
}
inline bool cache_affinity_option(ir::Json const* value) noexcept {
    return value->is_object() && value->size() == 2 && value->contains("kind") &&
           cache_affinity_kind(&value->at("kind")) && value->contains("profile") &&
           value->at("profile").is_string();
}
inline bool owns_cache_affinity(EndpointConfig const* config) noexcept {
    return config->model_options.contains("cache_affinity");
}
inline std::uint64_t protocol_control_count(ir::Json const* node, std::string_view key) noexcept {
    if (!node->is_object())
        return 0;
    std::uint64_t count = node->contains(key) ? 1 : 0;
    for (auto field : {"content", "output"}) {
        auto blocks = node->find(field);
        if (blocks != node->end() && blocks->is_array())
            for (auto block = (*blocks).cbegin(); block != (*blocks).cend(); ++block)
                if (block->is_object() && block->contains(key))
                    ++count;
    }
    return count;
}
inline void strip_cache_control(ir::Json* node) {
    if (!node->is_object())
        return;
    node->erase("cache_control");
    node->erase("prompt_cache_breakpoint");
}
// Only protocol envelopes. Tool schemas, arguments and nested user data are
// never traversed. The cleanup is applied as a node is emitted, before sealing L.
inline void strip_cache_envelope(EndpointConfig const* config, ir::Json* node,
                                 bool compact_markers) {
    if ((!owns_cache_affinity(config) && !compact_markers) || !node->is_object())
        return;
    strip_cache_control(node);
    for (auto field : {"content", "output"}) {
        auto blocks = node->find(field);
        if (blocks != node->end() && blocks->is_array())
            for (auto block = (*blocks).begin(); block != (*blocks).end(); ++block)
                strip_cache_control(&*block);
    }
}
inline ShapeStatus append_cache_affinity(EndpointConfig const* config, ir::Request const* request,
                                         ir::Json* body, CacheAffinityKind kind,
                                         std::string_view profile, std::string_view empty_scope) {
    if (kind == CacheAffinityKind::none)
        return {};
    // Deliberately synthesize only the small canonical identity, never the
    // prompt or replay JSON. Order is the sorted-key portable hash contract.
    ir::Json identity = ir::Json::object();
    if (!profile.empty())
        wire_json::put(&identity, "cache_profile", profile);
    wire_json::put(&identity, "endpoint", config->endpoint_id);
    wire_json::put(&identity, "model", config->model_id);
    // Detached checkpoints keep a private operation scope for admission and
    // continuation, but their frozen prefix belongs to the resident cache.
    auto const scope = std::string_view(request->logical_scope_id);
    auto const resident_checkpoint = request->frozen_input && scope.starts_with("compact:");
    wire_json::put(&identity, "scope",
                   resident_checkpoint ? std::string_view("pal:resident")
                                       : (scope.empty() ? empty_scope : scope));
    wire_json::put(&identity, "shape", config->shape.value);
    if (auto error = validate_wire_json(&identity))
        return request_ir_failure(error->kind, std::string(error->diagnostic));
    auto bytes = identity.dump();
    std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
    if (!SHA256(interop::octets(bytes.data()), bytes.size(), digest.data()))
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
        wire_json::put(body, "prompt_cache_key", key);
    if (kind == CacheAffinityKind::session || kind == CacheAffinityKind::key_session)
        wire_json::put(body, "session_id", transfer::move(key));
    return {};
}
inline ShapeStatus apply_cache_affinity(EndpointConfig const* config, ir::Request const* request,
                                        ir::Json* body) {
    auto policy = config->model_options.find("cache_affinity");
    if (policy == config->model_options.end())
        return {};
    if (!cache_affinity_option(&*policy))
        return unsupported_request("invalid automatic cache affinity");
    return append_cache_affinity(config, request, body, *cache_affinity_kind(&policy->at("kind")),
                                 policy->at("profile").get_ref<std::string const&>(), "default");
}
}
