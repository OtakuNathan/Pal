#pragma once
#include "../../include/pal_native/transfer.hpp"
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
inline bool eligible(CacheMarkerEvidence const* evidence, ir::Json const* body) {
    if (evidence->mode != CacheMarkerMode::explicit_tail || evidence->points.empty() ||
        !body->contains("max_output_tokens"))
        return false;
    if (auto choice = body->find("tool_choice");
        choice != body->end() && *choice != "auto" && *choice != "none")
        return false;
    return true;
}
inline std::optional<std::string> compact_proof_error(CacheMarkerEvidence const* old,
                                                      CacheMarkerEvidence const* next) {
    if (old->mode != next->mode || old->gateway != next->gateway || old->root != next->root)
        return "Responses compact marker policy changed";
    if (old->cache_key != next->cache_key)
        return "Responses compact cache affinity changed";
    if (old->points.empty())
        return "Responses compact previous marker missing";
    auto previous = old->points.back();
    for (auto point = next->points.begin(); point != next->points.end(); ++point)
        if (point->root == previous.root && point->item == previous.item &&
            point->lane == previous.lane && point->block == previous.block)
            return point->fingerprint == previous.fingerprint
                       ? std::nullopt
                       : std::optional<std::string>(
                             "Responses compact marked prefix bytes changed");
    return "Responses compact previous marker not retained";
}
inline ShapeResult<WirePair> assemble(ir::Json const* body, std::span<WireSplice const> splices,
                                      WireStorage* storage) {
    auto cache_options = body->find("prompt_cache_options");
    bool strip_comparison = cache_options != body->end() && cache_options->is_object() &&
                            cache_options->contains("comparison_response_id");
    RootWireEdits edits{"max_output_tokens",
                        "input",
                        "stream",
                        {},
                        {},
                        {},
                        false,
                        strip_comparison ? "prompt_cache_options" : ""};
    WireWriter writer(lease::access::make_rw(*storage));
    writer.root(body, splices, &edits);
    auto result = transfer::move(writer).finish();
    if (std::holds_alternative<Failure>(result))
        return std::get<Failure>(transfer::move(result));
    auto source = std::get<0>(transfer::move(result));
    if (!edits.number_chunk || !edits.array_end_chunk || !edits.array_nonempty ||
        *edits.number_chunk >= source.size() || *edits.array_end_chunk >= source.size() ||
        (edits.omitted_chunk && *edits.omitted_chunk >= source.size()) ||
        bool(edits.omitted_chunk) != body->contains("stream") ||
        bool(edits.replaced_chunk) != strip_comparison ||
        (edits.replaced_chunk && *edits.replaced_chunk >= source.size()))
        return invalid_shape_request("Responses keepalive wire edit extent");
    auto budget = seal_bytes(storage, "16");
    if (std::holds_alternative<Failure>(budget))
        return std::get<Failure>(transfer::move(budget));
    auto ping = seal_bytes(
        storage,
        R"(,{"role":"user","content":[{"type":"input_text","text":"Reply only with PING. Do not call tools."}]})");
    if (std::holds_alternative<Failure>(ping))
        return std::get<Failure>(transfer::move(ping));
    std::optional<http::UploadChunk> heartbeat_options;
    if (strip_comparison) {
        auto options = *cache_options;
        options.erase("comparison_response_id");
        auto sealed = seal_bytes(storage, options.dump());
        if (std::holds_alternative<Failure>(sealed))
            return std::get<Failure>(transfer::move(sealed));
        heartbeat_options.emplace(std::get<0>(transfer::move(sealed)));
    }
    std::vector<http::UploadChunk> heartbeat;
    heartbeat.reserve(source.size() + 1);
    for (std::size_t i = 0; i < source.size(); ++i) {
        if (i == *edits.array_end_chunk)
            heartbeat.push_back(std::exchange(std::get<0>(ping), {}));
        if (edits.omitted_chunk && i == *edits.omitted_chunk)
            continue;
        if (i == *edits.number_chunk)
            heartbeat.push_back(std::exchange(std::get<0>(budget), {}));
        else if (i == edits.replaced_chunk)
            heartbeat.push_back(std::exchange(*heartbeat_options, {}));
        else
            heartbeat.push_back(source[i]);
    }
    return WirePair{http::ChunkBody{transfer::move(source)},
                    http::ChunkBody{transfer::move(heartbeat)}};
}
}
