#pragma once
#include "frozen_projection.hpp"

namespace pal::native_v1::model::shapes::responses_keepalive {
struct Carrier {
    MarkerCarrierTicket ticket;
    http::Request heartbeat;
    CacheMarkerEvidence markers;
};
struct WirePair {
    http::ChunkBody generation, heartbeat;
};
inline bool eligible(CacheMarkerEvidence const& evidence, ir::Json const& body) {
    if (evidence.mode != CacheMarkerMode::explicit_tail || evidence.points.empty() ||
        !body.contains("max_output_tokens"))
        return false;
    if (auto choice = body.find("tool_choice");
        choice != body.end() && *choice != "auto" && *choice != "none")
        return false;
    return true;
}
inline std::optional<std::string> compact_proof_error(CacheMarkerEvidence const& old,
                                                      CacheMarkerEvidence const& next) {
    if (old.mode != next.mode || old.gateway != next.gateway || old.root != next.root)
        return "Responses compact marker policy changed";
    if (old.cache_key != next.cache_key)
        return "Responses compact cache affinity changed";
    if (old.points.empty())
        return "Responses compact previous marker missing";
    auto previous = old.points.back();
    for (auto const& point : next.points)
        if (point.root == previous.root && point.item == previous.item &&
            point.lane == previous.lane && point.block == previous.block)
            return point.fingerprint == previous.fingerprint
                       ? std::nullopt
                       : std::optional<std::string>(
                             "Responses compact marked prefix bytes changed");
    return "Responses compact previous marker not retained";
}
inline ShapeResult<WirePair> assemble(ir::Json const& body, std::span<WireSplice const> splices,
                                      WireStorage& storage) {
    RootWireEdits edits{"max_output_tokens", "input", "stream", {}, {}, {}, false};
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
        return invalid_shape_request("Responses keepalive wire edit extent");
    auto budget = seal_bytes(storage, "16");
    if (auto* error = std::get_if<Failure>(&budget))
        return std::move(*error);
    auto ping = seal_bytes(
        storage,
        R"(,{"role":"user","content":[{"type":"input_text","text":"Reply only with PING. Do not call tools."}]})");
    if (auto* error = std::get_if<Failure>(&ping))
        return std::move(*error);
    std::vector<http::UploadChunk> heartbeat;
    heartbeat.reserve(source.size() + 1);
    for (std::size_t i = 0; i < source.size(); ++i) {
        if (i == *edits.array_end_chunk)
            heartbeat.push_back(std::move(std::get<0>(ping)));
        if (edits.omitted_chunk && i == *edits.omitted_chunk)
            continue;
        if (i == *edits.number_chunk)
            heartbeat.push_back(std::move(std::get<0>(budget)));
        else
            heartbeat.push_back(source[i]);
    }
    return WirePair{http::ChunkBody{std::move(source)}, http::ChunkBody{std::move(heartbeat)}};
}
}
