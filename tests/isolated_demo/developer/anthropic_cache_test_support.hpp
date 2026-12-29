#pragma once
#include "pal_native/anthropic_cache_evidence.hpp"
#include "pal_native/transfer.hpp"
namespace anthropic_test {
namespace ac = pal::native_v1::model::anthropic_cache;
using Json = pal::native_v1::ir::Json;
inline std::uint64_t tokens(ac::Fact const* fact) {
    return *fact ? (*fact)->tokens : 0;
}
constexpr std::string_view decisions[] = {
    "unavailable",       "submitted_reuse",    "below_provider_minimum", "economic_advance",
    "economic_batching", "target_unavailable", "slot_deferred"};
constexpr std::string_view labels[] = {"stable", "anchor_submitted", "frontier_submitted",
                                       "anchor_candidate", "frontier_candidate"};
inline std::string_view ttl(ac::Ttl value) {
    return value == ac::Ttl::hour ? "1h" : "5m";
}
inline std::string id(ac::Fact const* fact) {
    return *fact ? (*fact)->message_id : "";
}
inline std::string fingerprint(ac::Fact const* fact) {
    return *fact ? (*fact)->fingerprint : "";
}
inline std::string epoch(std::optional<ac::Epoch> const* fact) {
    return *fact ? (*fact)->turn + ':' + (*fact)->fingerprint : "";
}
inline Json track(ac::TrackPlan const* value) {
    return {{"name", value->track == ac::Track::anchor ? "anchor" : "frontier"},
            {"ttl", ttl(value->ttl)},
            {"decision", decisions[static_cast<unsigned>(value->decision)]},
            {"epoch_key", epoch(&value->epoch)},
            {"submitted_message_id", id(&value->submitted)},
            {"submitted_fingerprint", fingerprint(&value->submitted)},
            {"submitted_prefix_tokens", tokens(&value->submitted)},
            {"target_message_id", id(&value->target)},
            {"target_fingerprint", fingerprint(&value->target)},
            {"target_prefix_tokens", tokens(&value->target)},
            {"candidate_message_id", value->candidate ? id(&value->target) : ""},
            {"planning_base_tokens", value->base},
            {"reprocessed_delta_tokens", value->delta},
            {"projected_reprocessed_tokens", value->projected},
            {"estimated_net_tokens", value->net}};
}
inline Json plan_json(ac::Plan value) {
    Json points = Json::array();
    for (auto point = value.points.begin(); point != value.points.end(); ++point)
        points.push_back({{"label", labels[static_cast<unsigned>(point->label)]},
                          {"message_id", point->span.message_id},
                          {"ttl", ttl(point->ttl)},
                          {"prefix_tokens", point->span.tokens}});
    return {{"sequence", value.ticket.sequence},
            {"incarnation", value.ticket.incarnation},
            {"estimated_prefix_tokens", value.estimated_prefix_tokens},
            {"anchor", track(&value.anchor)},
            {"frontier", track(&value.frontier)},
            {"points", pal::native_v1::transfer::move(points)}};
}
}
