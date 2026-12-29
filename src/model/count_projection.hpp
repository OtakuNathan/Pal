#pragma once
#include "../include/pal_native/transfer.hpp"
#include "pal_native/model_host_values.hpp"

namespace pal::native_v1::model {
// The budget owner has already decoded the inline suffix and sealed its tools.
// Projection supplies only prefix pins and an offset into the measured messages.
inline bool valid_measured_prefix(CountProjection const* layout, bool has_left,
                                  ir::ActiveInput measured) noexcept {
    return layout->active_input == measured && (!layout->skip || has_left) &&
           (!has_left ||
            (!layout->detached && layout->leading.empty() && layout->preamble.empty()));
}
inline bool valid_measured_prefix(CountProjection const* layout, bool has_left) noexcept {
    return valid_measured_prefix(layout, has_left, {});
}

inline std::variant<ir::RequestRef, Failure> project_measured_input(ir::RequestRef source,
                                                                    CountProjection layout) {
    auto invalid = [](std::string_view reason) {
        return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                            std::string(reason));
    };
    if (!source || !source->messages || source->has_prefix())
        return invalid("invalid retained count input");
    // A detached L can carry a separately pinned active R. Inline prefixes
    // and skip offsets still cannot be combined with an exact detached L.
    if (layout.detached &&
        (layout.active || layout.skip || !layout.leading.empty() || !layout.preamble.empty()))
        return invalid("conflicting retained count prefixes");
    if (layout.skip > source->messages->size() ||
        ((layout.active || layout.active_input) && layout.skip) ||
        (layout.active && layout.active_input))
        return invalid("invalid retained count offset");
    auto tail = std::span<ir::Message const>(*source->messages.get()).subspan(layout.skip);
    auto pinned = layout.active ? std::span<ir::Message const>(*layout.active.get())
                                : std::span<ir::Message const>{};
    bool normalize = false;
    for (auto message = tail.begin(); message != tail.end(); ++message) {
        if (ir::invalid_model_context(&*message))
            return invalid("invalid authored context identity");
        if (message->controls.recovery_replay != ir::RecoveryReplay::none &&
            (message->controls.recovery_replay != ir::RecoveryReplay::preserve ||
             message->role != ir::Role::assistant || message->state != ir::State::complete ||
             !message->replay || message->prompt_region == ir::Region::stable_system ||
             message->prompt_region == ir::Region::settled_history))
            return host_failure(FailureKind::unsupported, Extent::not_submitted,
                                "invalid private recovery replay");
        normalize |= !message->metadata.empty();
    }
    if (!layout.preamble.empty()) {
        auto parsed = ir::parse_json(layout.preamble);
        if (std::holds_alternative<ir::Error>(parsed))
            return invalid(std::get<ir::Error>(parsed).diagnostic);
        auto batch = ir::decode_messages(std::get<ir::Json>(transfer::move(parsed)));
        if (std::holds_alternative<ir::Error>(batch))
            return invalid(std::get<ir::Error>(batch).diagnostic);
        layout.leading.prepend(std::get<ir::MessageBatch>(transfer::move(batch)));
    }
    std::optional<ir::FrozenInput> promoted;
    if (layout.active_input && !layout.leading.empty()) {
        std::vector<ir::MessageSlice> ranges;
        ranges.reserve(layout.leading.size());
        for (std::size_t i = 0; i < layout.leading.size(); ++i) {
            auto prefix = layout.leading[i];
            if (!prefix)
                return invalid("missing retained leading batch");
            auto range = ir::MessageSlice::select(prefix, 0, prefix->size());
            if (std::holds_alternative<ir::Error>(range))
                return invalid(std::get<ir::Error>(range).diagnostic);
            if (!prefix->empty())
                ranges.push_back(std::get<ir::MessageSlice>(transfer::move(range)));
        }
        auto sealed = ir::NativeValues::seal_input(transfer::move(ranges));
        if (std::holds_alternative<ir::Error>(sealed))
            return invalid(std::get<ir::Error>(sealed).diagnostic);
        promoted.emplace(std::get<ir::FrozenInput>(transfer::move(sealed)));
    }
    auto leading = promoted ? ir::StableBatchList{} : std::exchange(layout.leading, {});
    auto detached = promoted ? *transfer::move(promoted) : std::exchange(layout.detached, {});
    std::optional<ir::MessageBatch> assembled;
    if (leading.empty() && pinned.empty() && !layout.skip && !normalize)
        assembled.emplace(source->messages);
    else if (leading.empty() && layout.active && tail.empty())
        assembled.emplace(std::exchange(layout.active, {}));
    else {
        std::vector<ir::Message> joined;
        auto total = tail.size();
        auto add = [max = joined.max_size(), total = &total](std::size_t count) {
            if (count > max - *total)
                return false;
            *total += count;
            return true;
        };
        if (!add(pinned.size()))
            return invalid("retained count extent overflow");
        for (std::size_t i = 0; i < leading.size(); ++i) {
            auto prefix = leading[i];
            if (!prefix || !add(prefix->size()))
                return invalid("invalid retained count prefix");
        }
        joined.reserve(total);
        for (std::size_t i = 0; i < leading.size(); ++i) {
            auto prefix = leading[i];
            joined.insert(joined.end(), prefix->begin(), prefix->end());
        }
        joined.insert(joined.end(), pinned.begin(), pinned.end());
        for (auto m = tail.begin(); m != tail.end(); ++m) {
            auto view = ir::MetadataView(lease::access::make_ro(std::as_const(*m)),
                                         ir::MetadataSelection::model);
            auto metadata = view.materialize();
            joined.push_back({m->role, m->parts, m->message_id, m->state, m->semantic_kind,
                              m->prompt_region, m->replay, transfer::move(metadata),
                              m->instruction_scope, ir::projected_context_owner(&*m), m->controls});
        }
        auto sealed = ir::NativeValues::seal_messages(transfer::move(joined));
        if (std::holds_alternative<ir::Error>(sealed))
            return invalid(std::get<ir::Error>(sealed).diagnostic);
        assembled.emplace(std::get<ir::MessageBatch>(transfer::move(sealed)));
    }
    auto batch = *transfer::move(assembled);
    if (batch == source->messages && !detached && !layout.active_input)
        return source;
    auto wire = source->projected(transfer::move(batch), {}, transfer::move(detached),
                                  transfer::move(layout).active_input);
    auto sealed = ir::NativeValues::seal_request(transfer::move(wire));
    if (std::holds_alternative<ir::Error>(sealed))
        return invalid(std::get<ir::Error>(sealed).diagnostic);
    return std::get<ir::RequestRef>(transfer::move(sealed));
}
}
