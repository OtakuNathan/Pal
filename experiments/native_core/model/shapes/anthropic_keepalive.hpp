#pragma once
#include "frozen_projection.hpp"
#include "anthropic_compact_proof.hpp"
#include "pal_native/anthropic_cache_evidence.hpp"

namespace pal::native_v1::model::shapes::anthropic_cache {

// A heartbeat is a new transport request but not a new generation plan.
// Both manifests own the very same sealed content chunks; only the tiny
// budget and optional gateway tail differ.
struct KeepaliveWirePair {
    http::ChunkBody generation, heartbeat;
};

inline bool keepalive_eligible(ir::Json const& payload) {
    auto type_is = [&](std::string_view field, std::string_view type) {
        auto found = payload.find(field);
        if (found == payload.end() || !found->is_object())
            return false;
        auto kind = found->find("type");
        return kind != found->end() && kind->is_string() &&
               kind->get_ref<std::string const&>() == type;
    };
    if (type_is("thinking", "enabled") || type_is("tool_choice", "tool") ||
        type_is("tool_choice", "any"))
        return false;
    if (auto output = payload.find("output_config");
        output != payload.end() && output->is_object()) {
        auto format = output->find("format");
        if (format != output->end() && !format->is_null() && !format->empty())
            return false;
    }
    if (auto tools = payload.find("tools"); tools != payload.end() && tools->is_array())
        for (auto const& tool : *tools) {
            if (!tool.is_object())
                return false;
            auto kind = tool.find("type");
            if (kind != tool.end() && !kind->is_null() && *kind != "custom")
                return false;
        }
    return true;
}

inline ShapeResult<KeepaliveWirePair> assemble_keepalive_pair(ir::Json const& body,
                                                              std::span<WireSplice const> splices,
                                                              WireStorage& storage, bool gateway) {
    RootWireEdits edits{"max_tokens", "messages", "stream", {}, {}, {}, false};
    WireWriter writer(lease::access::make_rw(storage));
    writer.root(body, splices, &edits);
    auto result = std::move(writer).finish();
    if (auto* error = std::get_if<Failure>(&result))
        return std::move(*error);
    auto source = std::move(std::get<0>(result));
    if (!edits.number_chunk || !edits.array_end_chunk || !edits.array_nonempty ||
        *edits.number_chunk >= source.size() || *edits.array_end_chunk >= source.size() ||
        (edits.omitted_chunk && *edits.omitted_chunk >= source.size()) ||
        bool(edits.omitted_chunk) != body.contains("stream"))
        return invalid_shape_request("Anthropic keepalive wire edit extent");
    auto budget = seal_bytes(storage, gateway ? "1" : "0");
    if (auto* error = std::get_if<Failure>(&budget))
        return std::move(*error);
    std::optional<http::UploadChunk> ping;
    if (gateway) {
        auto value = seal_bytes(storage, R"(,{"role":"user","content":"Reply with PING only."})");
        if (auto* error = std::get_if<Failure>(&value))
            return std::move(*error);
        ping = std::move(std::get<0>(value));
    }
    std::vector<http::UploadChunk> heartbeat;
    heartbeat.reserve(source.size() + bool(ping));
    for (std::size_t i = 0; i < source.size(); ++i) {
        if (i == *edits.array_end_chunk && ping)
            heartbeat.push_back(*ping);
        if (edits.omitted_chunk && i == *edits.omitted_chunk)
            continue;
        if (i == *edits.number_chunk)
            heartbeat.push_back(std::move(std::get<0>(budget)));
        else
            heartbeat.push_back(source[i]);
    }
    return KeepaliveWirePair{http::ChunkBody{std::move(source)},
                             http::ChunkBody{std::move(heartbeat)}};
}

struct KeepaliveCarrier {
    Ticket ticket;
    http::Request heartbeat;
    // Exact accepted original marked wire for a future cold compact proof.
    http::ChunkBody original;
    CompactBoundaries boundaries;
};

} // namespace pal::native_v1::model::shapes::anthropic_cache
