#pragma once
#include "../include/pal_native/drain.hpp"
#include "left_segments.hpp"
#include "compact_result.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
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
inline bool decimal(DecimalRanges const* ranges, std::uint32_t code) noexcept {
    auto found = std::ranges::upper_bound(*ranges, code, {}, &DecimalRanges::value_type::first);
    return found != ranges->begin() && code <= std::prev(found)->second;
}
inline MarkerResult seal_marker(flux_foundry::lite_ptr<const ir::Json> prefix, MarkerFacts facts) {
    if (!prefix || !prefix->is_array() || facts.endpoint.empty() || facts.model.empty() ||
        facts.origin.empty() || facts.adapter.empty())
        return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                            "invalid compact marker facts");
    using Json = ir::Json;
    Json fields{{"version", 1},
                {"origin", facts.origin},
                {"covered_prefix", Json::array()},
                {"adapter", std::exchange(facts.adapter, {})}};
    if (facts.base && facts.effective)
        wire_json::put(&fields, "pal_effort_pin",
                       Json{{"endpoint_id", facts.endpoint},
                            {"model_id", facts.model},
                            {"route_origin", std::exchange(facts.origin, {})},
                            {"wire_shape", facts.shape},
                            {"base", std::exchange(*facts.base, {})},
                            {"effective", std::exchange(*facts.effective, {})}});
    return replay::CompactMarkerPin{flux_foundry::make_lite_ptr<const replay::CompactMarkerData>(
        replay::CompactMarkerData{std::exchange(facts.endpoint, {}), std::exchange(facts.model, {}),
                                  transfer::move(fields), transfer::move(prefix),
                                  std::exchange(facts.shape, {})})};
}
inline MarkerResult bind_marker(replay::CompactMarkerPin marker, Tokens count) {
    if (!marker.value || marker.value->fields.contains("input_token_upper_bound"))
        return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                            "compact marker already bound or missing");
    auto data = *marker.value;
    wire_json::put(&data.fields, "input_token_upper_bound", count);
    return replay::CompactMarkerPin{
        flux_foundry::make_lite_ptr<const replay::CompactMarkerData>(transfer::move(data))};
}
inline MarkerResult seal_evidence(CompactionEvidence source,
                                  std::optional<CompactionEvidence> successor, MarkerRoute route,
                                  std::string endpoint, std::optional<std::string> base) {
    if (!route.decimals || !source.covered_prefix.is_array() ||
        (successor && !successor->covered_prefix.is_array()))
        return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                            "invalid compact marker evidence");
    if (successor &&
        history::compact_preamble::covers_successor(
            &source.covered_prefix, &successor->covered_prefix,
            [decimals = route.decimals](std::uint32_t cp) { return decimal(&*decimals, cp); }))
        wire_json::replace(&source.covered_prefix, std::exchange(successor->covered_prefix, {}));
    return seal_marker(
        flux_foundry::make_lite_ptr<const ir::Json>(std::exchange(source.covered_prefix, {})),
        {transfer::move(endpoint), std::exchange(route.model, {}), std::exchange(route.origin, {}),
         std::exchange(route.adapter, {}), transfer::move(base),
         std::exchange(source.effective_effort, {}), std::exchange(route.shape, {})});
}
inline bool matches_replay(ir::MessageView message, replay::CompactMarkerPin const* marker,
                           replay::CompactOutputPin const* output) {
    if (!marker->value || !marker->value->prefix || !output->value ||
        message.role != ir::Role::assistant || message.semantic_kind != "conversation_continuity" ||
        !message.parts.empty() || !message.replay)
        return false;
    return message.read_replay([marker, output](ir::Replay const* replay) {
        if (replay->source_payload)
            return false;
        auto const* expected = &*marker->value;
        if (replay->shape.value != expected->shape || replay->endpoint_id != expected->endpoint ||
            replay->model_id != expected->model || !replay->payload.is_object() ||
            replay->payload.size() != 2)
            return false;
        auto fields = replay->payload.find("_pal_compaction"),
             body = replay->payload.find("output");
        if (fields == replay->payload.end() || !fields->is_object() ||
            fields->size() != expected->fields.size() || body == replay->payload.end() ||
            *body != *output->value)
            return false;
        for (auto it = expected->fields.begin(); it != expected->fields.end(); ++it) {
            auto found = fields->find(it.key());
            if (found == fields->end() ||
                *found != (it.key() == "covered_prefix" ? *expected->prefix : it.value()))
                return false;
        }
        return true;
    });
}
inline bool matches_successor(ir::RequestRef const* request, replay::CompactMarkerPin const* marker,
                              replay::CompactOutputPin const* output) {
    if (!*request || !(*request)->messages)
        return false;
    auto inspect = [marker, output](ir::MessageRange messages) -> std::optional<bool> {
        for (auto message : messages) {
            if (message.role == ir::Role::system || message.role == ir::Role::developer)
                continue;
            return matches_replay(message, marker, output);
        }
        return {};
    };
    if ((*request)->frozen_input)
        for (auto slice : (*request)->frozen_input->slices())
            if (auto found = inspect(slice.messages()))
                return *found;
    if ((*request)->active_input)
        for (auto slice : (*request)->active_input->slices())
            if (auto found = inspect(slice.messages()))
                return *found;
    return inspect(ir::MessageRange((*request)->messages)).value_or(false);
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
inline ir::Result<ir::RequestRef> build_successor(ir::RequestRef base, bool pending,
                                                  replay::CompactMarkerPin marker,
                                                  replay::CompactOutputPin output,
                                                  std::string identity, ir::FrozenInput fixed) {
    if (!base || !base->messages || !marker.value || !output.value)
        return ir::Error{ir::ErrorKind::schema, "missing native compact successor base"};
    CompactEnvelope seed_payload;
    if (auto error =
            seed_payload.attach(marker, output, marker.value->endpoint, marker.value->model))
        return *error;
    ir::Message message;
    message.role = ir::Role::assistant;
    message.message_id.assign(transfer::move(identity));
    message.semantic_kind.assign("conversation_continuity");
    message.replay.emplace(ir::Replay{{marker.value->shape},
                                      marker.value->endpoint,
                                      marker.value->model,
                                      transfer::move(seed_payload).payload,
                                      {}});
    std::vector<ir::Message> messages;
    messages.push_back(transfer::move(message));
    auto created = ir::NativeValues::seal_messages(transfer::move(messages));
    if (std::holds_alternative<ir::Error>(created))
        return std::get<ir::Error>(transfer::move(created));
    auto seed = std::get<ir::MessageBatch>(transfer::move(created));
    auto seal = [base](ir::Result<ir::FrozenInput> inserted) -> ir::Result<ir::RequestRef> {
        if (std::holds_alternative<ir::Error>(inserted))
            return std::get<ir::Error>(transfer::move(inserted));
        auto empty = ir::NativeValues::seal_messages({});
        if (std::holds_alternative<ir::Error>(empty))
            return std::get<ir::Error>(transfer::move(empty));
        return ir::NativeValues::seal_request(
            base->projected(std::get<ir::MessageBatch>(transfer::move(empty)), {},
                            std::get<ir::FrozenInput>(transfer::move(inserted)), {}));
    };
    if (!pending) {
        // The resident owns prospective fixed instructions and may retain
        // an exact active human R. Insert the continuity between them, and
        // count the real successor, rather than submitting R to /compact.
        if (fixed) {
            auto layout = replay::ordinary_successor_layout(fixed);
            if (!layout)
                return ir::Error{ir::ErrorKind::schema, "invalid native opaque successor layout"};
            return seal(ir::NativeValues::splice_input(fixed, *layout, transfer::move(seed)));
        }
        return ir::NativeValues::seal_request(base->projected(transfer::move(seed), {}, {}, {}));
    }
    auto stable = [base]() -> ir::Result<ir::FrozenInput> {
        if (base->frozen_input)
            return base->frozen_input;
        std::vector<ir::MessageSlice> ranges;
        for (auto batch : transfer::Drain{left_segments(base->left)}) {
            if (!batch || batch->empty())
                continue;
            auto range = ir::MessageSlice::select(batch, 0, batch->size());
            if (std::holds_alternative<ir::Error>(range))
                return std::get<ir::Error>(transfer::move(range));
            ranges.push_back(std::get<ir::MessageSlice>(transfer::move(range)));
        }
        return ir::NativeValues::seal_input(transfer::move(ranges));
    }();
    if (std::holds_alternative<ir::Error>(stable))
        return std::get<ir::Error>(transfer::move(stable));
    auto closed = base->active_input
                      ? ir::NativeValues::append_active(
                            std::get<ir::FrozenInput>(transfer::move(stable)), base->active_input)
                      : transfer::move(stable);
    if (std::holds_alternative<ir::Error>(closed))
        return std::get<ir::Error>(transfer::move(closed));
    auto prefix = std::get<ir::FrozenInput>(transfer::move(closed));
    auto complete = base->messages->empty()
                        ? ir::Result<ir::FrozenInput>{prefix}
                        : ir::NativeValues::splice_input(prefix, prefix->count, base->messages);
    if (std::holds_alternative<ir::Error>(complete))
        return std::get<ir::Error>(transfer::move(complete));
    auto frozen = std::get<ir::FrozenInput>(transfer::move(complete));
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
    return seal(
        ir::NativeValues::splice_input(transfer::move(frozen), leading, transfer::move(seed)));
}

}
