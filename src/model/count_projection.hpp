#pragma once
#include "pal_native/model_host_values.hpp"

namespace pal::native_v1::model {
// The budget owner has already decoded the inline suffix and sealed its tools.
// Projection supplies only prefix pins and an offset into the measured messages.
inline bool valid_measured_prefix(CountProjection const& layout,
                                  std::optional<LeftAccess> const& left,
                                  ir::ActiveInput const& measured = {}) noexcept {
    return layout.active_input == measured && (!layout.skip || left) &&
           (!left || (!layout.detached && layout.leading.empty() && layout.preamble.empty()));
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
    auto tail = std::span<ir::Message const>(*source->messages).subspan(layout.skip);
    auto pinned = layout.active ? std::span<ir::Message const>(*layout.active)
                                : std::span<ir::Message const>{};
    bool normalize = false;
    for (auto const& message : tail) {
        if (ir::invalid_model_context(message))
            return invalid("invalid authored context identity");
        if (message.controls.recovery_replay != ir::RecoveryReplay::none &&
            (message.controls.recovery_replay != ir::RecoveryReplay::preserve ||
             message.role != ir::Role::assistant || message.state != ir::State::complete ||
             !message.replay || message.prompt_region == ir::Region::stable_system ||
             message.prompt_region == ir::Region::settled_history))
            return host_failure(FailureKind::unsupported, Extent::not_submitted,
                                "invalid private recovery replay");
        normalize |= !message.metadata.empty();
    }
    if (!layout.preamble.empty()) {
        auto parsed = ir::parse_json(layout.preamble);
        if (auto* error = std::get_if<ir::Error>(&parsed))
            return invalid(error->diagnostic);
        auto batch = ir::decode_messages(std::move(std::get<ir::Json>(parsed)));
        if (auto* error = std::get_if<ir::Error>(&batch))
            return invalid(error->diagnostic);
        layout.leading.prepend(std::move(std::get<ir::MessageBatch>(batch)));
    }
    if (layout.active_input && !layout.leading.empty()) {
        std::vector<ir::MessageSlice> ranges;
        ranges.reserve(layout.leading.size());
        for (std::size_t i = 0; i < layout.leading.size(); ++i) {
            auto const& prefix = layout.leading[i];
            if (!prefix)
                return invalid("missing retained leading batch");
            auto range = ir::MessageSlice::select(prefix, 0, prefix->size());
            if (auto* error = std::get_if<ir::Error>(&range))
                return invalid(error->diagnostic);
            if (!prefix->empty())
                ranges.push_back(std::get<ir::MessageSlice>(std::move(range)));
        }
        auto sealed = ir::NativeValues::seal_input(std::move(ranges));
        if (auto* error = std::get_if<ir::Error>(&sealed))
            return invalid(error->diagnostic);
        layout.detached = std::get<ir::FrozenInput>(std::move(sealed));
        layout.leading = {};
    }
    ir::MessageBatch batch;
    if (layout.leading.empty() && pinned.empty() && !layout.skip && !normalize)
        batch = source->messages;
    else if (layout.leading.empty() && layout.active && tail.empty())
        batch = std::move(layout.active);
    else {
        std::vector<ir::Message> joined;
        auto total = tail.size();
        auto add = [&](std::size_t count) {
            if (count > joined.max_size() - total)
                return false;
            total += count;
            return true;
        };
        if (!add(pinned.size()))
            return invalid("retained count extent overflow");
        for (std::size_t i = 0; i < layout.leading.size(); ++i) {
            auto const& prefix = layout.leading[i];
            if (!prefix || !add(prefix->size()))
                return invalid("invalid retained count prefix");
        }
        joined.reserve(total);
        for (std::size_t i = 0; i < layout.leading.size(); ++i) {
            auto const& prefix = layout.leading[i];
            joined.insert(joined.end(), prefix->begin(), prefix->end());
        }
        joined.insert(joined.end(), pinned.begin(), pinned.end());
        for (auto const& m : tail) {
            auto view = ir::MetadataView(m, ir::MetadataSelection::model);
            auto metadata = view.materialize();
            joined.push_back({m.role, m.parts, m.message_id, m.state, m.semantic_kind,
                              m.prompt_region, m.replay, std::move(metadata), m.instruction_scope,
                              ir::projected_context_owner(m), m.controls});
        }
        auto sealed = ir::NativeValues::seal_messages(std::move(joined));
        if (auto* error = std::get_if<ir::Error>(&sealed))
            return invalid(error->diagnostic);
        batch = std::move(std::get<ir::MessageBatch>(sealed));
    }
    if (batch == source->messages && !layout.detached && !layout.active_input)
        return source;
    ir::Request wire{std::move(batch),
                     source->tools,
                     source->policy,
                     source->model_hint,
                     source->logical_scope_id,
                     source->request_instructions,
                     {},
                     std::move(layout.detached),
                     std::move(layout.active_input)};
    auto sealed = ir::NativeValues::seal_request(std::move(wire));
    if (auto* error = std::get_if<ir::Error>(&sealed))
        return invalid(error->diagnostic);
    return std::move(std::get<ir::RequestRef>(sealed));
}
}
