#pragma once
#include "turn_table.hpp"
#include "pal_native/compact_request.hpp"

namespace pal::native_v1::history {
// A canonical compact operation retains the visible ranges of its sealed source. Preserve a separate
// budget/compatibility view only when filtering local metadata changed the IR.
struct FrozenCompactInput {
    TableOutcome outcome{};
    std::vector<std::string> ids{};
    ProjectionFacts facts{};
    ir::FrozenInput wire{}, raw{};
    std::size_t leading = 0;
    ir::ActiveInput range_wire{}, range_raw{};
};
template <class CheckWindow>
inline std::variant<ir::Message, TableOutcome> compact_continuity(ir::Message const& seed,
                                                                  CheckWindow check_window) {
    ir::Message value;
    value.message_id = "continuity:" + seed.message_id;
    value.semantic_kind = "conversation_continuity";
    value.prompt_region = ir::Region::settled_history;
    value.owner.conversation.continuity_id = seed.message_id;
    if (seed.replay && seed.replay->payload.contains("_pal_compaction")) {
        if (!check_window(*seed.replay))
            return TableOutcome{TableCode::unsupported,
                                "legacy compact window requires validation"};
        value.role = ir::Role::assistant;
        value.replay = seed.replay;
    } else {
        for (auto const& part : seed.parts)
            if (std::holds_alternative<ir::ArtifactRef>(part))
                return TableOutcome{TableCode::unsupported,
                                    "compact seed requires artifact exposure"};
        value.parts.emplace_back(ir::Text{continuity_reference_text(summary_rendered_text(seed))});
        value.controls.cache_boundary = ir::CacheBoundary::continuity_start;
    }
    return value;
}
enum class CompactSide { source, successor };
class CompactInputBuilder {
    FrozenCompactInput out;
    std::vector<ir::MessageSlice> ranges;
    bool filter_metadata = false;
    std::size_t hidden = 0;
    const HistoricalArtifactProjection artifacts_;

  public:
    explicit CompactInputBuilder(
        HistoricalArtifactProjection artifacts = HistoricalArtifactProjection::refuse) noexcept
        : artifacts_(artifacts) {}
    std::size_t hidden_count() const noexcept {
        return hidden;
    }
    void reserve(std::size_t count) {
        out.ids.reserve(count);
    }
    TableOutcome append(ir::MessageBatch const& owner, std::size_t index, bool closed = true) {
        if (!owner || index >= owner->size())
            return {TableCode::invalid, "invalid compact source range"};
        auto const& message = (*owner)[index];
        if (message.instruction_scope != ir::Scope::persistent)
            return {TableCode::unsupported, "scoped compact preamble"};
        auto policy = closed ? artifacts_ : HistoricalArtifactProjection::refuse;
        auto normalized = TurnTable::wire_needs_normalization(message, out.facts, false, policy);
        if (auto* error = std::get_if<TableOutcome>(&normalized))
            return *error;
        filter_metadata |= std::get<bool>(normalized);
        // The raw request view remains pre-metadata-filter, but may not
        // contain unresolved references. The source span still owns the
        // original archival L1 message and is used for archive installation.
        auto selected = owner;
        if (policy == HistoricalArtifactProjection::unavailable && has_artifact_refs(message)) {
            auto projected = ir::NativeValues::seal_messages({unavailable_artifacts(message)});
            if (auto* error = std::get_if<ir::Error>(&projected))
                return table_error(*error);
            selected = std::get<ir::MessageBatch>(std::move(projected));
            index = 0;
        }
        if (ranges.empty() || !ranges.back().extend(selected, index)) {
            auto range = ir::MessageSlice::select(selected, index, 1);
            if (auto* error = std::get_if<ir::Error>(&range))
                return table_error(*error);
            ranges.push_back(std::get<ir::MessageSlice>(std::move(range)));
        }
        if (out.leading == out.ids.size() &&
            (message.role == ir::Role::system || message.role == ir::Role::developer))
            ++out.leading;
        out.ids.emplace_back(message.message_id);
        return {};
    }
    template <class CheckWindow>
    TableOutcome append_turn(ir::Json const& meta, SubmissionSpan const& messages, CompactSide side,
                             CheckWindow check_window, bool closed = true) {
        std::set<std::string, std::less<>> excluded;
        if (auto context = meta.find("prompt_context_state"); context != meta.end()) {
            if (!context->is_object())
                return {TableCode::unsupported, "legacy compact context"};
            auto values = context->find("excluded");
            if (values != context->end()) {
                if (!values->is_array())
                    return {TableCode::unsupported, "legacy compact exclusions"};
                for (auto const& id : *values) {
                    if (!id.is_string())
                        return {TableCode::unsupported, "legacy compact exclusion identity"};
                    excluded.insert(id.get<std::string>());
                }
            }
        }
        for (std::size_t i = 0; i < messages.size(); ++i) {
            auto const& message = messages.at(i);
            if (excluded.contains(message.message_id) ||
                message.instruction_scope == ir::Scope::next_user_message) {
                ++hidden;
                continue;
            }
            auto const& context = message.owner.context;
            if (message.semantic_kind == "pal_prompt_context" &&
                context.truthy(ir::ContextField::authored)) {
                auto key = context.text(ir::ContextField::key);
                if (key &&
                    *key ==
                        "reference:memory.prompt.default:memory_current_summary:Conversation summary") {
                    ++hidden;
                    continue;
                }
                auto scope = context.text(ir::ContextField::scope_turn);
                if (message.role == ir::Role::developer && (!scope || *scope != "")) {
                    ++hidden;
                    continue;
                }
            }
            if ((side == CompactSide::source &&
                 message.semantic_kind == "runtime_context_summary") ||
                i >= messages.end - messages.begin) {
                std::variant<ir::Message, TableOutcome> projected =
                    side == CompactSide::source &&
                            message.semantic_kind == "runtime_context_summary"
                        ? compact_continuity(message, check_window)
                        : std::variant<ir::Message, TableOutcome>(message);
                if (auto* error = std::get_if<TableOutcome>(&projected))
                    return {*error};
                std::vector<ir::Message> single;
                single.emplace_back(std::get<ir::Message>(std::move(projected)));
                auto sealed = ir::NativeValues::seal_messages(std::move(single));
                if (auto* error = std::get_if<ir::Error>(&sealed))
                    return {table_error(*error)};
                if (auto status = append(std::get<ir::MessageBatch>(sealed), 0, closed); !status)
                    return {status};
            } else {
                auto where = messages.base->locate(messages.begin + i);
                if (auto status = append(where.batch, where.index, closed); !status)
                    return {status};
            }
        }
        return {};
    }
    FrozenCompactInput finish() && {
        auto sealed = ir::NativeValues::seal_input(std::move(ranges));
        if (auto* error = std::get_if<ir::Error>(&sealed))
            return {table_error(*error)};
        out.raw = std::get<ir::FrozenInput>(std::move(sealed));
        if (filter_metadata) {
            auto projected = ir::NativeValues::model_input(out.raw);
            if (auto* error = std::get_if<ir::Error>(&projected))
                return {table_error(*error)};
            out.wire = std::get<ir::FrozenInput>(std::move(projected));
        } else
            out.wire = out.raw;
        return std::move(out);
    }
};
// The resident already owns the fixed preamble. It is passed directly as
// a sealed batch, not serialized by a facade or selected from legacy
// metadata on each compact request.
template <class CheckWindow>
inline FrozenCompactInput project_owned_frozen_compact(
    FrozenSpanPin pin, ir::MessageBatch preamble, bool require_full_cut, CheckWindow check_window,
    bool canonical_regions = false,
    HistoricalArtifactProjection artifacts = HistoricalArtifactProjection::refuse) {
    if (!pin.value || !preamble)
        return {{TableCode::invalid, "missing native compact source or preamble"}};
    auto count = preamble->size();
    for (auto const& turn : pin.value->turns) {
        if (!turn.header)
            return {{TableCode::invalid, "compact source header unavailable"}};
        if (turn.messages.size() > std::numeric_limits<std::size_t>::max() - count)
            return {{TableCode::exhausted, "compact source size overflow"}};
        count += turn.messages.size();
    }
    CompactInputBuilder builder(artifacts);
    builder.reserve(count);
    for (std::size_t i = 0; i < preamble->size(); ++i)
        if (auto status = builder.append(preamble, i); !status)
            return {status};
    for (auto const& turn : pin.value->turns)
        if (auto status =
                builder.append_turn(turn.header->metadata, turn.messages, CompactSide::source,
                                    check_window, turn.header->state != TurnState::active);
            !status)
            return {status};
    // The archive proof covers the physical span. The model projection
    // accounts separately for messages suppressed by existing visibility rules.
    auto hidden = builder.hidden_count();
    auto out = std::move(builder).finish();
    if (out.outcome && require_full_cut && (hidden > count || out.ids.size() != count - hidden))
        return {{TableCode::unsupported, "semantic compact requires complete frozen source"}};
    // Hot compact must describe the same preamble and closed-history ranges
    // as ordinary generation. Overlay the model view only; keep raw archive
    // messages and their immutable backing batches intact.
    if (out.outcome && canonical_regions) {
        auto fixed_count = preamble->size();
        if (!out.wire || fixed_count > out.wire->count)
            return {{TableCode::invalid, "compact region extent mismatch"}};
        auto regions = ir::NativeValues::compose_input(
            {{out.wire, 0, fixed_count, ir::Region::stable_system},
             {out.wire, fixed_count, out.wire->count - fixed_count, ir::Region::settled_history}});
        if (auto* error = std::get_if<ir::Error>(&regions))
            return {table_error(*error)};
        out.wire = std::get<ir::FrozenInput>(std::move(regions));
    }
    return out;
}
template <class CheckWindow>
inline FrozenCompactInput project_frozen_compact(FrozenSpanPin pin, std::string fallback_stable,
                                                 bool require_full_cut, CheckWindow check_window) {
    if (!pin.value)
        return {{TableCode::invalid, "missing frozen compact source"}};
    ir::Json const* stable = nullptr;
    for (auto const& turn : pin.value->turns) {
        if (!turn.header)
            return {{TableCode::invalid, "compact source header unavailable"}};
        auto const& meta = turn.header->metadata;
        auto context = meta.find("prompt_context_state");
        if (context == meta.end())
            continue;
        if (!context->is_object())
            return {{TableCode::unsupported, "legacy compact context"}};
        auto preamble = context->find("stable");
        if (preamble != context->end() && visibility::truthy(*preamble))
            stable = &*preamble;
    }
    ir::Json fallback;
    if (!stable) {
        auto parsed = ir::parse_json(fallback_stable);
        if (auto* e = std::get_if<ir::Error>(&parsed))
            return {table_error(*e)};
        fallback = std::get<ir::Json>(std::move(parsed));
        stable = &fallback;
    }
    auto decoded = ir::decode_messages(*stable);
    if (std::holds_alternative<ir::Error>(decoded))
        return {{TableCode::unsupported, "compact preamble requires compatibility decoding"}};
    return project_owned_frozen_compact(std::move(pin),
                                        std::get<ir::MessageBatch>(std::move(decoded)),
                                        require_full_cut, check_window);
}
struct CompactSuccessorPin {
    std::shared_ptr<const FrozenCompactInput> value;
};
struct TableCompactSuccessor {
    TableOutcome outcome{};
    CompactSuccessorPin pin{};
};
template <class CheckWindow>
inline TableCompactSuccessor
project_owned_compact_successor(TurnTable const& table, FrozenSpanPin const& pin,
                                ir::MessageBatch preamble, CheckWindow check_window) {
    if (!preamble)
        return {{TableCode::invalid, "missing native compact successor preamble"}};
    CompactInputBuilder builder(table.artifact_projection());
    for (std::size_t i = 0; i < preamble->size(); ++i)
        if (auto status = builder.append(preamble, i); !status)
            return {status};
    auto status = table.visit_compact_right(
        pin, [&](auto const& metadata, SubmissionSpan const& messages, TurnState state) {
            return builder.append_turn(metadata, messages, CompactSide::successor, check_window,
                                       state != TurnState::active);
        });
    if (!status)
        return {status};
    auto input = std::move(builder).finish();
    if (!input.outcome)
        return {input.outcome};
    return {{}, {std::make_shared<const FrozenCompactInput>(std::move(input))}};
}
template <class CheckWindow>
inline TableCompactSuccessor project_compact_successor(TurnTable const& table,
                                                       FrozenSpanPin const& pin, std::string stable,
                                                       CheckWindow check_window) {
    auto parsed = ir::parse_json(stable);
    if (auto* e = std::get_if<ir::Error>(&parsed))
        return {table_error(*e)};
    auto decoded = ir::decode_messages(std::move(std::get<ir::Json>(parsed)));
    if (auto* e = std::get_if<ir::Error>(&decoded))
        return {table_error(*e)};
    return project_owned_compact_successor(
        table, pin, std::get<ir::MessageBatch>(std::move(decoded)), check_window);
}
using CompactJsonRead = lease::access::shared_access<ir::Json const>;
using CompactPrefixRef = std::optional<CompactJsonRead>;
inline std::optional<ir::Json> copy_compact_prefix(CompactPrefixRef prefix) {
    if (!prefix)
        return {};
    return prefix->read([](ir::Json const& value) { return std::optional<ir::Json>(value); });
}
inline TableOutcome attach_compact_output(ir::Replay& replay, CompactJsonRead output,
                                          CompactPrefixRef prefix,
                                          model::replay::CompactMarkerPin marker) {
    auto owned_prefix = copy_compact_prefix(std::move(prefix));
    auto error = output.read([&replay, prefix = std::move(owned_prefix),
                              marker = std::move(marker)](ir::Json const& value) mutable {
        return model::replay::attach_compact_payload(replay.payload, value, std::move(prefix),
                                                     std::move(marker), replay.endpoint_id,
                                                     replay.model_id);
    });
    if (error)
        return table_error(*error);
    return {};
}
template <class CheckWindow>
inline TurnResult decode_pinned_compact_turn(std::string_view payload, CompactJsonRead output,
                                             CheckWindow check_window, CompactPrefixRef prefix = {},
                                             model::replay::CompactMarkerPin marker = {}) {
    auto parsed = ir::parse_json(payload);
    if (auto* e = std::get_if<ir::Error>(&parsed))
        return table_error(*e);
    auto turn = std::get<ir::Json>(std::move(parsed));
    auto items = turn.find("messages");
    if (items == turn.end() || !items->is_array() || items->size() != 1 ||
        !items->front().contains("replay"))
        return TableOutcome{TableCode::schema, "invalid compact install message"};
    auto& replay = items->front().at("replay");
    if (!replay.contains("payload"))
        return TableOutcome{TableCode::schema, "missing compact install replay"};
    auto owned_prefix = copy_compact_prefix(std::move(prefix));
    auto error = output.read([&replay, prefix = std::move(owned_prefix),
                              marker = std::move(marker)](ir::Json const& value) mutable {
        return model::replay::attach_compact_envelope(replay, value, std::move(prefix),
                                                      std::move(marker));
    });
    if (error)
        return table_error(*error);
    auto decoded = decode_turn_fields(std::move(turn));
    if (auto* seed = std::get_if<DecodedTurn>(&decoded)) {
        auto const& msg = seed->value.messages->front();
        if (seed->value.state != TurnState::settled || msg.role != ir::Role::assistant ||
            msg.semantic_kind != "runtime_context_summary" ||
            msg.instruction_scope != ir::Scope::persistent || !msg.parts.empty() || !msg.replay ||
            msg.replay->source_payload || !check_window(*msg.replay))
            return TableOutcome{TableCode::schema, "invalid native compact install window"};
    }
    return decoded;
}
template <class CheckWindow>
inline FrozenCompactInput
insert_compact_seed(CompactSuccessorPin pin, std::string payload, CheckWindow check_window,
                    std::optional<CompactJsonRead> output = {}, CompactPrefixRef prefix = {},
                    model::replay::CompactMarkerPin marker = {}) {
    if (!pin.value)
        return {{TableCode::invalid, "missing compact successor"}};
    auto parsed = ir::parse_json(payload);
    if (auto* e = std::get_if<ir::Error>(&parsed))
        return {table_error(*e)};
    auto decoded = ir::decode_message(std::move(std::get<ir::Json>(parsed)));
    if (auto* e = std::get_if<ir::Error>(&decoded))
        return {table_error(*e)};
    auto message = std::get<ir::Message>(std::move(decoded));
    if (output) {
        if (!message.replay)
            return {{TableCode::schema, "missing compact successor replay"}};
        if (auto status = attach_compact_output(*message.replay, std::move(*output),
                                                std::move(prefix), std::move(marker));
            !status)
            return {status};
    }
    if (message.role != ir::Role::assistant || message.semantic_kind != "conversation_continuity" ||
        !message.replay || message.instruction_scope != ir::Scope::persistent ||
        !message.parts.empty() || !check_window(*message.replay))
        return {{TableCode::schema, "invalid compact successor seed"}};
    auto const& prior = *pin.value;
    FrozenCompactInput next;
    next.facts = prior.facts;
    auto normalized = TurnTable::wire_needs_normalization(message, next.facts);
    if (auto* error = std::get_if<TableOutcome>(&normalized))
        return {*error};
    next.leading = prior.leading;
    next.ids = prior.ids;
    next.ids.insert(next.ids.begin() + next.leading, message.message_id);
    std::vector<ir::Message> single;
    single.push_back(std::move(message));
    auto batch = ir::NativeValues::seal_messages(std::move(single));
    if (auto* e = std::get_if<ir::Error>(&batch))
        return {table_error(*e)};
    auto raw = ir::NativeValues::insert_input(prior.raw, prior.leading,
                                              std::get<ir::MessageBatch>(std::move(batch)));
    if (auto* e = std::get_if<ir::Error>(&raw))
        return {table_error(*e)};
    next.raw = std::get<ir::FrozenInput>(std::move(raw));
    if (prior.wire != prior.raw || std::get<bool>(normalized)) {
        auto wire = ir::NativeValues::model_input(next.raw);
        if (auto* e = std::get_if<ir::Error>(&wire))
            return {table_error(*e)};
        next.wire = std::get<ir::FrozenInput>(std::move(wire));
    } else
        next.wire = next.raw;
    return next;
}
using CompactInputView = ir::InputPin;
struct HistoryRange {
    CompactInputView wire, raw;
    std::size_t first, count;
    std::optional<ir::Region> region;
};
struct AuthoredHistoryRange {
    std::string wire, raw;
};
// The shell owns only authored fields. Separate immutable response owners
// retain semantic parts and replay; compact payloads use their existing pin.
struct PinnedHistoryMessage {
    std::string wire, raw;
    ir::ResponseRef parts{}, replay{};
    model::replay::CompactOutputPin compact{};
    std::shared_ptr<const ir::Json> prefix{};
    model::replay::CompactMarkerPin marker{};
};
struct HistoryRanges {
    std::vector<std::variant<HistoryRange, AuthoredHistoryRange, PinnedHistoryMessage>> values;
};
inline ir::Result<ir::MessageBatch>
decode_pinned_history_message(ir::Json shell, PinnedHistoryMessage const& pins) {
    auto decoded = model::replay::decode_pinned_message(
        std::move(shell), {pins.parts, pins.replay, pins.compact, pins.prefix, pins.marker});
    if (auto* error = std::get_if<ir::Error>(&decoded))
        return *error;
    auto message = std::get<ir::Message>(std::move(decoded));
    std::vector<ir::Message> values;
    values.push_back(std::move(message));
    return ir::NativeValues::seal_messages(std::move(values));
}

inline bool same_range_message(ir::MessageView a, ir::MessageView b) noexcept {
    using namespace submission_detail;
    if (a.message_id != b.message_id || a.role != b.role || a.state != b.state ||
        a.semantic_kind != b.semantic_kind || a.prompt_region != b.prompt_region ||
        a.instruction_scope != b.instruction_scope || !a.same_model_controls(b))
        return false;
    if (a.replay != b.replay)
        return false;
    if (a.replay && !a.same_replay_storage(b) && !a.read_replay([&](ir::Replay const& left) {
            return b.read_replay([&](ir::Replay const& right) {
                return replay_equal_with(left, right, frozen_json_equal);
            });
        }))
        return false;
    if (a.parts.size() != b.parts.size())
        return false;
    if (a.parts.data() == b.parts.data())
        return true;
    return a.parts.size() == b.parts.size() &&
           std::equal(a.parts.begin(), a.parts.end(), b.parts.begin(),
                      [](auto const& x, auto const& y) {
                          return part_equal_with(x, y, frozen_json_equal);
                      });
}
// The cold reader receives exact coextensive raw/wire slices. The native
// route only receives IDs, admission facts and immutable owner pins.
// Region overlays are checked as part of slice identity, not message copies.
inline FrozenCompactInput compose_history_ranges(HistoryRanges selected) {
    std::vector<ir::InputRange> raw_ranges, wire_ranges;
    raw_ranges.reserve(selected.values.size());
    wire_ranges.reserve(selected.values.size());
    bool share_views = true;
    for (auto& item : selected.values) {
        if (auto* range = std::get_if<HistoryRange>(&item)) {
            share_views &= range->raw == range->wire;
            raw_ranges.push_back(
                {std::move(range->raw), range->first, range->count, range->region});
            wire_ranges.push_back(
                {std::move(range->wire), range->first, range->count, range->region});
            continue;
        }
        if (auto* pinned = std::get_if<PinnedHistoryMessage>(&item)) {
            auto parsed = ir::parse_json(pinned->raw);
            if (auto* error = std::get_if<ir::Error>(&parsed))
                return {table_error(*error)};
            auto shell = std::get<ir::Json>(std::move(parsed));
            std::optional<ir::Json> alternate;
            bool model_view = false;
            if (pinned->raw != pinned->wire) {
                auto wire = ir::parse_json(pinned->wire);
                if (auto* error = std::get_if<ir::Error>(&wire))
                    return {table_error(*error)};
                alternate = std::get<ir::Json>(std::move(wire));
                // A standard metadata-only projection needs no second native body.
                // Compare only the authored shells before admitting native payloads.
                if (shell.is_object() && alternate->is_object()) {
                    auto rm = shell.find("metadata"), wm = alternate->find("metadata");
                    if (rm != shell.end() && wm != alternate->end() && rm->is_object() &&
                        wm->is_object() &&
                        submission_detail::frozen_json_equal(
                            ir::MetadataView(*rm, ir::MetadataSelection::model).materialize(),
                            *wm)) {
                        auto raw_fields = shell, wire_fields = *alternate;
                        raw_fields.erase("metadata");
                        wire_fields.erase("metadata");
                        model_view = submission_detail::frozen_json_equal(raw_fields, wire_fields);
                    }
                }
            }
            auto raw = decode_pinned_history_message(std::move(shell), *pinned);
            if (auto* error = std::get_if<ir::Error>(&raw))
                return {table_error(*error)};
            auto logical = std::get<ir::MessageBatch>(std::move(raw));
            raw_ranges.push_back({logical, 0, 1, {}});
            if (!alternate)
                wire_ranges.push_back({logical, 0, 1, {}});
            else if (model_view) {
                auto range = ir::MessageSlice::select(logical, 0, 1);
                if (auto* error = std::get_if<ir::Error>(&range))
                    return {table_error(*error)};
                auto frozen =
                    ir::NativeValues::seal_input({std::get<ir::MessageSlice>(std::move(range))});
                if (auto* error = std::get_if<ir::Error>(&frozen))
                    return {table_error(*error)};
                auto wire =
                    ir::NativeValues::model_input(std::get<ir::FrozenInput>(std::move(frozen)));
                if (auto* error = std::get_if<ir::Error>(&wire))
                    return {table_error(*error)};
                wire_ranges.push_back({std::get<ir::FrozenInput>(std::move(wire)), 0, 1, {}});
                share_views = false;
            } else {
                auto wire = decode_pinned_history_message(std::move(*alternate), *pinned);
                if (auto* error = std::get_if<ir::Error>(&wire))
                    return {table_error(*error)};
                wire_ranges.push_back({std::get<ir::MessageBatch>(std::move(wire)), 0, 1, {}});
                share_views = false;
            }
            continue;
        }
        auto& authored = std::get<AuthoredHistoryRange>(item);
        auto decode = [](std::string const& payload) -> ir::Result<ir::MessageBatch> {
            auto json = ir::parse_json(payload);
            if (auto* error = std::get_if<ir::Error>(&json))
                return *error;
            return ir::decode_messages(std::get<ir::Json>(std::move(json)));
        };
        auto raw = decode(authored.raw);
        if (auto* error = std::get_if<ir::Error>(&raw))
            return {table_error(*error)};
        auto logical = std::get<ir::MessageBatch>(std::move(raw));
        auto wire = authored.raw == authored.wire ? ir::Result<ir::MessageBatch>(logical)
                                                  : decode(authored.wire);
        if (auto* error = std::get_if<ir::Error>(&wire))
            return {table_error(*error)};
        auto mapped = std::get<ir::MessageBatch>(std::move(wire));
        share_views &= logical == mapped;
        if (logical->size() != mapped->size())
            return {{TableCode::invalid, "authored history range extent mismatch"}};
        raw_ranges.push_back({logical, 0, logical->size(), {}});
        wire_ranges.push_back({mapped, 0, mapped->size(), {}});
    }
    auto raw = ir::NativeValues::compose_input(std::move(raw_ranges));
    if (auto* error = std::get_if<ir::Error>(&raw))
        return {table_error(*error)};
    auto wire = share_views ? ir::Result<ir::FrozenInput>(std::get<ir::FrozenInput>(raw))
                            : ir::NativeValues::compose_input(std::move(wire_ranges));
    if (auto* error = std::get_if<ir::Error>(&wire))
        return {table_error(*error)};
    FrozenCompactInput out;
    out.raw = std::get<ir::FrozenInput>(std::move(raw));
    out.wire = std::get<ir::FrozenInput>(std::move(wire));
    if (out.raw->count != out.wire->count)
        return {{TableCode::invalid, "history range extent mismatch"}};
    out.ids.reserve(out.wire->count);
    std::set<std::string_view, std::less<>> seen;
    auto logical = out.raw->slices();
    auto ri = logical.begin();
    std::size_t position = 0;
    for (auto mapped : out.wire->slices()) {
        auto messages = mapped.messages();
        for (auto message : messages) {
            if (!share_views) {
                while (ri != logical.end() && position == (*ri).messages().size()) {
                    ++ri;
                    position = 0;
                }
                if (ri == logical.end())
                    return {{TableCode::invalid, "history range raw extent mismatch"}};
                auto original = (*ri).messages();
                if (!same_range_message(message, original[position++]))
                    return {{TableCode::invalid, "history range semantic identity mismatch"}};
            }
            if (message.state != ir::State::complete || !seen.insert(message.message_id).second)
                return {
                    {TableCode::invalid, "history range contains unclosed or duplicate message"}};
            if (out.leading == out.ids.size() &&
                (message.role == ir::Role::system || message.role == ir::Role::developer))
                ++out.leading;
            out.ids.emplace_back(message.message_id);
            out.facts.effort_update |= message.has_effort_update();
            out.facts.scoped_instruction |=
                message.instruction_scope == ir::Scope::next_user_message;
            if (message.replay)
                message.read_replay([&](ir::Replay const& replay) {
                    out.facts.replay_bindings.insert(
                        {replay.shape.value, replay.endpoint_id, replay.model_id});
                    out.facts.native_window |= replay.payload.contains("_pal_compaction");
                });
            for (auto const& part : message.parts) {
                out.facts.image |= std::holds_alternative<ir::Image>(part);
                out.facts.unbound_reasoning |=
                    std::holds_alternative<ir::Reasoning>(part) && !message.replay;
            }
        }
    }
    auto raw_active = ir::NativeValues::as_active_input(out.raw);
    if (auto* error = std::get_if<ir::Error>(&raw_active))
        return {table_error(*error)};
    auto wire_active = share_views ? raw_active : ir::NativeValues::as_active_input(out.wire);
    if (auto* error = std::get_if<ir::Error>(&wire_active))
        return {table_error(*error)};
    out.range_raw = std::get<ir::ActiveInput>(std::move(raw_active));
    out.range_wire = std::get<ir::ActiveInput>(std::move(wire_active));
    return out;
}
template <class Visit>
inline TableOutcome visit_compact_input(CompactInputView const& view, Visit visit) {
    if (auto* batch = std::get_if<ir::MessageBatch>(&view); batch && *batch)
        return visit(ir::MessageRange(*batch));
    if (auto* input = std::get_if<ir::FrozenInput>(&view); input && *input) {
        for (auto const& slice : (*input)->slices())
            if (auto status = visit(slice.messages()); !status)
                return status;
        return {};
    }
    return {TableCode::invalid, "missing compact input"};
}
inline TableRead read_compact_input(CompactInputView view) {
    ir::Json encoded = ir::Json::array();
    auto status = visit_compact_input(view, [&](auto messages) -> TableOutcome {
        for (auto const& message : messages) {
            auto value = ir::encode_message(message);
            if (auto* e = std::get_if<ir::Error>(&value))
                return table_error(*e);
            encoded.push_back(std::get<ir::Json>(std::move(value)));
        }
        return {};
    });
    if (!status)
        return {status, {}};
    return {{}, encoded.dump()};
}
inline TableIdRange compact_input_conversation_ids(CompactInputView view) {
    TableIdRange result;
    result.outcome = visit_compact_input(view, [&](auto messages) -> TableOutcome {
        for (auto const& m : messages)
            if (m.role != ir::Role::developer && m.role != ir::Role::system)
                result.ids.emplace_back(m.message_id);
        return {};
    });
    result.total = result.ids.size();
    return result;
}
} // namespace pal::native_v1::history
