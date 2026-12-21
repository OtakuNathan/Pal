#pragma once
#include "pal_native/model_host_values.hpp"
#include "replay_guard.hpp"
#include "../history/compact_preamble.hpp"
#include <array>
#include <algorithm>
#include <openssl/rand.h>

namespace pal::native_v1::model::compact {
inline std::optional<std::string> marker_base(std::optional<ir::Thinking> level) {
    constexpr std::array<std::string_view, 7> names{"off",  "minimal", "low", "medium",
                                                    "high", "xhigh",   "max"};
    if (!level || static_cast<unsigned>(*level) >= names.size())
        return {};
    return std::string(names[static_cast<unsigned>(*level)]);
}
inline bool decimal(DecimalRanges const& ranges, std::uint32_t code) noexcept {
    auto found =
        std::upper_bound(ranges.begin(), ranges.end(), code,
                         [](auto value, auto const& range) { return value < range.first; });
    return found != ranges.begin() && code <= std::prev(found)->second;
}
inline MarkerResult seal_marker(std::shared_ptr<const ir::Json> prefix, MarkerFacts facts) {
    if (!prefix || !prefix->is_array() || facts.endpoint.empty() || facts.model.empty() ||
        facts.origin.empty() || facts.adapter.empty())
        return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                            "invalid compact marker facts");
    using Json = ir::Json;
    Json fields{{"version", 1},
                {"origin", facts.origin},
                {"covered_prefix", Json::array()},
                {"adapter", std::move(facts.adapter)}};
    if (facts.base && facts.effective)
        fields["pal_effort_pin"] = Json{
            {"endpoint_id", facts.endpoint},           {"model_id", facts.model},
            {"route_origin", std::move(facts.origin)}, {"wire_shape", facts.shape},
            {"base", std::move(*facts.base)},          {"effective", std::move(*facts.effective)}};
    return replay::CompactMarkerPin{std::make_shared<const replay::CompactMarkerData>(
        replay::CompactMarkerData{std::move(facts.endpoint), std::move(facts.model),
                                  std::move(fields), std::move(prefix), std::move(facts.shape)})};
}
inline MarkerResult bind_marker(replay::CompactMarkerPin marker, Tokens count) {
    if (!marker.value || marker.value->fields.contains("input_token_upper_bound"))
        return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                            "compact marker already bound or missing");
    auto data = *marker.value;
    data.fields["input_token_upper_bound"] = count;
    return replay::CompactMarkerPin{
        std::make_shared<const replay::CompactMarkerData>(std::move(data))};
}
inline MarkerResult seal_evidence(CompactionEvidence source,
                                  std::optional<CompactionEvidence> successor, MarkerRoute route,
                                  std::string endpoint, std::optional<std::string> base) {
    if (!route.decimals || !source.covered_prefix.is_array() ||
        (successor && !successor->covered_prefix.is_array()))
        return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                            "invalid compact marker evidence");
    if (successor && history::compact_preamble::covers_successor(
                         source.covered_prefix, successor->covered_prefix,
                         [&](std::uint32_t cp) { return decimal(*route.decimals, cp); }))
        source.covered_prefix = std::move(successor->covered_prefix);
    return seal_marker(std::make_shared<const ir::Json>(std::move(source.covered_prefix)),
                       {std::move(endpoint), std::move(route.model), std::move(route.origin),
                        std::move(route.adapter), std::move(base),
                        std::move(source.effective_effort), std::move(route.shape)});
}
inline bool matches_replay(ir::MessageView message, replay::CompactMarkerPin const& marker,
                           replay::CompactOutputPin const& output) {
    if (!marker.value || !marker.value->prefix || !output.value ||
        message.role != ir::Role::assistant || message.semantic_kind != "conversation_continuity" ||
        !message.parts.empty() || !message.replay)
        return false;
    return message.read_replay([&](ir::Replay const& replay) {
        if (replay.source_payload)
            return false;
        auto const& expected = *marker.value;
        if (replay.shape.value != expected.shape || replay.endpoint_id != expected.endpoint ||
            replay.model_id != expected.model || !replay.payload.is_object() ||
            replay.payload.size() != 2)
            return false;
        auto fields = replay.payload.find("_pal_compaction"), body = replay.payload.find("output");
        if (fields == replay.payload.end() || !fields->is_object() ||
            fields->size() != expected.fields.size() || body == replay.payload.end() ||
            *body != *output.value)
            return false;
        for (auto it = expected.fields.begin(); it != expected.fields.end(); ++it) {
            auto found = fields->find(it.key());
            if (found == fields->end() ||
                *found != (it.key() == "covered_prefix" ? *expected.prefix : it.value()))
                return false;
        }
        return true;
    });
}
inline bool matches_successor(ir::RequestRef const& request, replay::CompactMarkerPin const& marker,
                              replay::CompactOutputPin const& output) {
    if (!request || !request->messages)
        return false;
    auto inspect = [&](ir::MessageRange messages) -> std::optional<bool> {
        for (auto message : messages) {
            if (message.role == ir::Role::system || message.role == ir::Role::developer)
                continue;
            return matches_replay(message, marker, output);
        }
        return {};
    };
    if (request->frozen_input)
        for (auto slice : request->frozen_input->slices())
            if (auto found = inspect(slice.messages()))
                return *found;
    if (request->active_input)
        for (auto slice : request->active_input->slices())
            if (auto found = inspect(slice.messages()))
                return *found;
    return inspect(ir::MessageRange(request->messages)).value_or(false);
}

inline std::variant<std::string, Failure> compact_seed_identity() {
    std::array<unsigned char, 16> random{};
    if (RAND_bytes(random.data(), random.size()) != 1)
        return host_failure(FailureKind::unavailable, Extent::not_submitted,
                            "compact seed identity generation failed");
    constexpr std::string_view digits = "0123456789abcdef";
    std::string identity;
    identity.reserve(random.size() * 2);
    for (auto byte : random) {
        identity.push_back(digits[byte >> 4]);
        identity.push_back(digits[byte & 15]);
    }
    return identity;
}
// Reuse the retained semantic batches; only the new continuity seed is authored.
inline ir::Result<ir::RequestRef>
build_successor(ir::RequestRef base, bool pending, replay::CompactMarkerPin marker,
                replay::CompactOutputPin output, std::string identity, ir::FrozenInput fixed = {}) {
    if (!base || !base->messages || !marker.value || !output.value)
        return ir::Error{ir::ErrorKind::schema, "missing native compact successor base"};
    ir::Json payload{{"_pal_compaction", ir::Json::object()}};
    if (auto error = replay::attach_compact_payload(payload, *output.value, {}, marker,
                                                    marker.value->endpoint, marker.value->model))
        return *error;
    ir::Message message;
    message.role = ir::Role::assistant;
    message.message_id = std::move(identity);
    message.semantic_kind = "conversation_continuity";
    message.replay.emplace(ir::Replay{{marker.value->shape},
                                      marker.value->endpoint,
                                      marker.value->model,
                                      std::move(payload),
                                      {}});
    std::vector<ir::Message> messages;
    messages.push_back(std::move(message));
    auto created = ir::NativeValues::seal_messages(std::move(messages));
    if (auto* error = std::get_if<ir::Error>(&created))
        return *error;
    auto seed = std::get<ir::MessageBatch>(std::move(created));
    ir::Request next{seed,
                     base->tools,
                     base->policy,
                     base->model_hint,
                     base->logical_scope_id,
                     base->request_instructions};
    if (!pending) {
        // The resident owns prospective fixed instructions and may retain
        // an exact active human R. Insert the continuity between them, and
        // count the real successor, rather than submitting R to /compact.
        if (fixed) {
            auto layout = replay::ordinary_successor_layout(fixed);
            if (!layout)
                return ir::Error{ir::ErrorKind::schema, "invalid native opaque successor layout"};
            auto inserted = ir::NativeValues::splice_input(fixed, *layout, std::move(seed));
            if (auto* error = std::get_if<ir::Error>(&inserted))
                return *error;
            auto empty = ir::NativeValues::seal_messages({});
            if (auto* error = std::get_if<ir::Error>(&empty))
                return *error;
            next.messages = std::get<ir::MessageBatch>(std::move(empty));
            next.frozen_input = std::get<ir::FrozenInput>(std::move(inserted));
        }
        return ir::NativeValues::seal_request(std::move(next));
    }

    auto frozen = base->frozen_input;
    if (!frozen) {
        std::vector<ir::MessageSlice> ranges;
        auto append = [&](ir::MessageBatch batch) -> ir::Status {
            if (!batch || batch->empty())
                return {};
            auto range = ir::MessageSlice::select(batch, 0, batch->size());
            if (auto* error = std::get_if<ir::Error>(&range))
                return *error;
            ranges.push_back(std::move(std::get<ir::MessageSlice>(range)));
            return {};
        };
        std::vector<ir::FrozenLeftRef> chain;
        for (auto left = base->left; left;
             left = left->read([](ir::FrozenLeftData const& data) { return data.parent; }))
            chain.push_back(left);
        for (auto it = chain.rbegin(); it != chain.rend(); ++it)
            if (auto error = append(
                    (*it)->read([](ir::FrozenLeftData const& data) { return data.segment; })))
                return *error;
        auto joined = ir::NativeValues::seal_input(std::move(ranges));
        if (auto* error = std::get_if<ir::Error>(&joined))
            return *error;
        frozen = std::get<ir::FrozenInput>(std::move(joined));
    }
    if (base->active_input) {
        auto joined = ir::NativeValues::append_active(frozen, base->active_input);
        if (auto* error = std::get_if<ir::Error>(&joined))
            return *error;
        frozen = std::get<ir::FrozenInput>(std::move(joined));
    }
    if (!base->messages->empty()) {
        auto appended = ir::NativeValues::splice_input(frozen, frozen->count, base->messages);
        if (auto* error = std::get_if<ir::Error>(&appended))
            return *error;
        frozen = std::get<ir::FrozenInput>(std::move(appended));
    }
    std::size_t leading = 0;
    bool found = false;
    for (auto slice : frozen->slices()) {
        for (auto item : slice.messages()) {
            if (item.role != ir::Role::system && item.role != ir::Role::developer) {
                found = true;
                break;
            }
            ++leading;
        }
        if (found)
            break;
    }
    auto inserted = ir::NativeValues::splice_input(frozen, leading, std::move(seed));
    if (auto* error = std::get_if<ir::Error>(&inserted))
        return *error;
    auto empty = ir::NativeValues::seal_messages({});
    if (auto* error = std::get_if<ir::Error>(&empty))
        return *error;
    next.messages = std::get<ir::MessageBatch>(std::move(empty));
    next.frozen_input = std::get<ir::FrozenInput>(std::move(inserted));
    return ir::NativeValues::seal_request(std::move(next));
}

}
