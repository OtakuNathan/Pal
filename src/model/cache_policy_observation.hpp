#pragma once
#include "pal_native/model_types.hpp"
#include <optional>
#include <string>
#include <vector>
namespace pal::native_v1::model::cache_status {
// Only labels cross into status. In particular no cache key, fingerprint,
// prompt bytes or message identity survives the open receipt.
struct Observation {
    std::string dialect, decision;
    std::vector<std::string> breakpoints;
};
inline std::string decision_name(anthropic_cache::Decision decision) {
    using D = anthropic_cache::Decision;
    switch (decision) {
    case D::unavailable:
        return "unavailable";
    case D::submitted_reuse:
        return "submitted_reuse";
    case D::below_provider_minimum:
        return "below_provider_minimum";
    case D::economic_advance:
        return "economic_advance";
    case D::economic_batching:
        return "economic_batching";
    case D::target_unavailable:
        return "target_unavailable";
    case D::slot_deferred:
        return "slot_deferred";
    }
    return "unavailable";
}
inline Observation opened(GenerationEvidence evidence) {
    Observation result;
    if (evidence.markers) {
        auto const* markers = &*evidence.markers;
        result.dialect.assign(markers->gateway ? "openrouter_openai_explicit"
                              : markers->root == CacheMarkerRoot::messages
                                  ? "openai_chat_explicit"
                                  : "openai_responses_explicit");
        result.decision.assign(markers->mode == CacheMarkerMode::hybrid ? "hybrid_fixed_anchors"
                                                                        : "session_chase_tail");
        for (auto point = markers->points.cbegin(); point != markers->points.cend(); ++point) {
            switch (point->label) {
            case CacheMarkerLabel::stable:
                result.breakpoints.emplace_back("stable");
                break;
            case CacheMarkerLabel::anchor_fixed:
                result.breakpoints.emplace_back("anchor_fixed");
                break;
            case CacheMarkerLabel::tail_current:
                result.breakpoints.emplace_back("tail_current");
                break;
            case CacheMarkerLabel::tail_previous:
                result.breakpoints.emplace_back("tail_previous");
                break;
            }
        }
    } else if (evidence.anthropic) {
        auto const* receipt = &*evidence.anthropic;
        result.dialect.assign(receipt->gateway ? "openrouter_anthropic_explicit"
                                               : "anthropic_explicit");
        result.decision.assign("anchor:" + decision_name(receipt->plan.anchor.decision) +
                               ";frontier:" + decision_name(receipt->plan.frontier.decision));
        for (auto point = receipt->plan.points.begin(); point != receipt->plan.points.end();
             ++point) {
            using L = anthropic_cache::Label;
            switch (point->label) {
            case L::stable:
                result.breakpoints.emplace_back("stable");
                break;
            case L::anchor_submitted:
                result.breakpoints.emplace_back("anchor_submitted");
                break;
            case L::frontier_submitted:
                result.breakpoints.emplace_back("frontier_submitted");
                break;
            case L::anchor_candidate:
                result.breakpoints.emplace_back("anchor_candidate");
                break;
            case L::frontier_candidate:
                result.breakpoints.emplace_back("frontier_candidate");
                break;
            }
        }
    }
    return result;
}
}
