#pragma once
#include <pal_native/closed_receipt.hpp>
#include <set>

namespace pal::native_v1::model::closed_receipt {
inline bool supported(ir::Message const* msg) {
    if (msg->replay || msg->state != ir::State::complete || msg->parts.empty())
        return false;
    switch (msg->role) {
    case ir::Role::user:
        return msg->parts.size() == 1 && std::holds_alternative<ir::Text>(msg->parts.front());
    case ir::Role::assistant:
    case ir::Role::tool:
        for (auto part = msg->parts.begin(); part != msg->parts.end(); ++part) {
            if (msg->role == ir::Role::tool) {
                if (!std::holds_alternative<ir::ToolResult>(*part))
                    return false;
            } else if (!std::holds_alternative<ir::Text>(*part) &&
                       !std::holds_alternative<ir::ToolCall>(*part))
                return false;
        }
        return true;
    default:
        return false;
    }
}
// One accepted batch only. The first round includes its opening user
// message. A continuation starts after the previous tool results. A new
// user interjection can reopen a provider row and needs normal projection.
inline bool complete_round(ir::MessageBatch batch, std::size_t previous_items) noexcept {
    if (!batch)
        return false;
    auto assistant = previous_items ? 0u : 1u;
    if (batch->size() < assistant + 2 || (!previous_items && batch->front().role != ir::Role::user))
        return false;
    auto const* answer = &batch->at(assistant);
    if (answer->role != ir::Role::assistant || answer->parts.empty())
        return false;
    auto part = answer->parts.cbegin();
    if (std::holds_alternative<ir::Text>(*part))
        ++part;
    std::set<std::string_view> ids;
    for (std::size_t i = assistant + 1; i < batch->size(); ++i) {
        auto const* results = &batch->at(i);
        if (results->role != ir::Role::tool || results->parts.empty())
            return false;
        for (auto value = results->parts.cbegin(); value != results->parts.cend(); ++value) {
            if (part == answer->parts.cend())
                return false;
            auto const* call = std::get_if<ir::ToolCall>(&*part);
            auto const* result = std::get_if<ir::ToolResult>(&*value);
            if (!call || !result || call->call_id.empty() || call->name.empty() ||
                call->call_id != result->call_id || call->name != result->name ||
                !ids.insert(call->call_id).second)
                return false;
            ++part;
        }
    }
    return part == answer->parts.cend() && !ids.empty();
}
template <class Shape, Layout layout, bool round = false>
Result encode(ir::MessageBatch source, std::size_t previous_items,
              IoPort<WireStorage> port) noexcept {
    if (!port.get() || !port.get()->observes_runs())
        return Refusal::freeze;

    EndpointConfig config{};
    typename Shape::ProjectionState state{};
    auto* lane = [](typename Shape::ProjectionState* projection) {
        if constexpr (layout == Layout::responses)
            return &projection->input;
        else if constexpr (layout == Layout::interactions)
            return &projection->steps;
        else
            return &projection->messages;
    }(&state);
    lane->frozen_items = previous_items;
    if (!source || source->empty())
        return Refusal::unsupported;
    if constexpr (round) {
        if (!complete_round(source, previous_items))
            return Refusal::unsupported;
    } else if (source->front().role != ir::Role::user || source->back().role != ir::Role::assistant)
        return Refusal::unsupported;
    std::vector<std::size_t> spans;
    spans.reserve(source->size());
    for (std::size_t i = 0; i < source->size(); ++i) {
        if (!supported(&source->at(i)))
            return Refusal::unsupported;
        // For these layouts accept text before calls only.
        if (source->at(i).role == ir::Role::assistant) {
            auto* parts = &source->at(i).parts;
            for (std::size_t k = 0; k < parts->size(); ++k)
                if (auto* text = std::get_if<ir::Text>(&parts->at(k));
                    text && (k || text->text.empty()))
                    return Refusal::unsupported;
        }
        auto slice = ir::MessageSlice::select(source, i, 1);
        auto* selected = std::get_if<ir::MessageSlice>(&slice);
        auto start = lane->tail.size();
        if (!selected || Shape::append_projection(&config, &state, selected->view().messages()))
            return Refusal::projection;
        if (lane->tail.size() <= start)
            return Refusal::unsupported;
        spans.push_back(lane->tail.size());
    }
    if constexpr (layout == Layout::messages) {
        // The ordinary block ends before a user. A tool round ends before
        // generation. A following user would reopen the final tool row.
        if (state.economic || !state.system.empty() ||
            lane->tail.back().at("role") != (round ? "user" : "assistant") ||
            lane->freeze(port.get(), false, false))
            return Refusal::freeze;
    } else if (Shape::freeze_projection(&state, port.get(), false))
        return Refusal::freeze;
    if (lane->frozen.size() != 1 || lane->frozen_items < previous_items ||
        lane->frozen_items - previous_items != spans.back())
        return Refusal::freeze;
    return Run{transfer::move(spans)};
}
template <class Shape, Layout layout, bool round = false> Image const* descriptor() noexcept {
    static constexpr Image image{abi, sizeof(Image), Shape::shape, layout,
                                 encode<Shape, layout, round>};
    return &image;
}
}
