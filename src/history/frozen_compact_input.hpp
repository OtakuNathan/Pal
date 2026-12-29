#pragma once
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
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
inline std::variant<ir::Message, TableOutcome> compact_continuity(ir::Message const* seed,
                                                                  CheckWindow check_window) {
    ir::Message value;
    value.message_id.assign("continuity:" + seed->message_id);
    value.semantic_kind.assign("conversation_continuity");
    value.prompt_region = ir::Region::settled_history;
    value.owner.conversation.continuity_id.emplace<std::string>(seed->message_id);
    if (seed->replay && seed->replay->payload.contains("_pal_compaction")) {
        if (!check_window(&*seed->replay))
            return TableOutcome{TableCode::unsupported,
                                "legacy compact window requires validation"};
        value.role = ir::Role::assistant;
        value.replay.emplace(*seed->replay);
    } else {
        for (auto part = seed->parts.cbegin(); part != seed->parts.cend(); ++part)
            if (std::holds_alternative<ir::ArtifactRef>(*part))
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
    explicit CompactInputBuilder(HistoricalArtifactProjection artifacts) noexcept
        : artifacts_(artifacts) {}
    CompactInputBuilder() noexcept : CompactInputBuilder(HistoricalArtifactProjection::refuse) {}

    std::size_t hidden_count() const noexcept {
        return hidden;
    }
    void reserve(std::size_t count) {
        out.ids.reserve(count);
    }
    TableOutcome append(ir::MessageBatch owner, std::size_t index, bool closed) {
        if (!owner || index >= owner->size())
            return {TableCode::invalid, "invalid compact source range"};
        auto const* message = &(*owner.get())[index];
        if (message->instruction_scope != ir::Scope::persistent)
            return {TableCode::unsupported, "scoped compact preamble"};
        auto policy = closed ? artifacts_ : HistoricalArtifactProjection::refuse;
        auto normalized = TurnTable::wire_needs_normalization(message, &out.facts, false, policy);
        if (std::holds_alternative<TableOutcome>(normalized))
            return std::get<TableOutcome>(transfer::move(normalized));
        filter_metadata |= std::get<bool>(normalized);
        // The raw request view remains pre-metadata-filter, but may not
        // contain unresolved references. The source span still owns the
        // original archival L1 message and is used for archive installation.
        std::optional<ir::MessageBatch> alternative;
        if (policy == HistoricalArtifactProjection::unavailable && has_artifact_refs(message)) {
            auto projected = ir::NativeValues::seal_messages({unavailable_artifacts(*message)});
            if (std::holds_alternative<ir::Error>(projected))
                return table_error(std::get<ir::Error>(transfer::move(projected)));
            alternative.emplace(std::get<ir::MessageBatch>(transfer::move(projected)));
            index = 0;
        }
        auto selected = alternative ? *transfer::move(alternative) : owner;
        if (ranges.empty() || !ranges.back().extend(selected, index)) {
            auto range = ir::MessageSlice::select(transfer::move(selected), index, 1);
            if (std::holds_alternative<ir::Error>(range))
                return table_error(std::get<ir::Error>(transfer::move(range)));
            ranges.push_back(std::get<ir::MessageSlice>(transfer::move(range)));
        }
        if (out.leading == out.ids.size() &&
            (message->role == ir::Role::system || message->role == ir::Role::developer))
            ++out.leading;
        out.ids.emplace_back(message->message_id);
        return {};
    }
    template <class CheckWindow>
    TableOutcome append_turn(ir::Json const* meta, SubmissionSpan messages, CompactSide side,
                             CheckWindow check_window, bool closed) {
        std::set<std::string, std::less<>> excluded;
        if (auto context = meta->find("prompt_context_state"); context != meta->end()) {
            if (!context->is_object())
                return {TableCode::unsupported, "legacy compact context"};
            auto values = context->find("excluded");
            if (values != context->end()) {
                if (!values->is_array())
                    return {TableCode::unsupported, "legacy compact exclusions"};
                for (auto id = (*values).cbegin(); id != (*values).cend(); ++id) {
                    if (!id->is_string())
                        return {TableCode::unsupported, "legacy compact exclusion identity"};
                    excluded.insert(id->get<std::string>());
                }
            }
        }
        for (std::size_t i = 0; i < messages.size(); ++i) {
            auto const* message = messages.at(i);
            if (excluded.contains(message->message_id) ||
                message->instruction_scope == ir::Scope::next_user_message) {
                ++hidden;
                continue;
            }
            auto const* context = &message->owner.context;
            if (message->semantic_kind == "pal_prompt_context" &&
                context->truthy(ir::ContextField::authored)) {
                auto key = context->text(ir::ContextField::key);
                if (key &&
                    *key ==
                        "reference:memory.prompt.default:memory_current_summary:Conversation summary") {
                    ++hidden;
                    continue;
                }
                auto scope = context->text(ir::ContextField::scope_turn);
                if (message->role == ir::Role::developer && (!scope || *scope != "")) {
                    ++hidden;
                    continue;
                }
            }
            if ((side == CompactSide::source &&
                 message->semantic_kind == "runtime_context_summary") ||
                i >= messages.end - messages.begin) {
                std::variant<ir::Message, TableOutcome> projected =
                    side == CompactSide::source &&
                            message->semantic_kind == "runtime_context_summary"
                        ? compact_continuity(message, check_window)
                        : std::variant<ir::Message, TableOutcome>(*message);
                if (std::holds_alternative<TableOutcome>(projected))
                    return {std::get<TableOutcome>(transfer::move(projected))};
                std::vector<ir::Message> single;
                single.emplace_back(std::get<ir::Message>(transfer::move(projected)));
                auto sealed = ir::NativeValues::seal_messages(transfer::move(single));
                if (std::holds_alternative<ir::Error>(sealed))
                    return {table_error(std::get<ir::Error>(transfer::move(sealed)))};
                if (auto status =
                        append(std::get<ir::MessageBatch>(transfer::move(sealed)), 0, closed);
                    !status)
                    return {status};
            } else {
                auto where = messages.base->locate(messages.begin + i);
                if (auto status = append(std::exchange(where.batch, {}), where.index, closed);
                    !status)
                    return {status};
            }
        }
        return {};
    }
    FrozenCompactInput finish() {
        auto sealed = ir::NativeValues::seal_input(std::exchange(ranges, {}));
        if (std::holds_alternative<ir::Error>(sealed))
            return {table_error(std::get<ir::Error>(transfer::move(sealed)))};
        auto raw = std::get<ir::FrozenInput>(transfer::move(sealed));
        auto wire =
            filter_metadata ? ir::NativeValues::model_input(raw) : ir::Result<ir::FrozenInput>(raw);
        if (std::holds_alternative<ir::Error>(wire))
            return {table_error(std::get<ir::Error>(transfer::move(wire)))};
        return {{},
                std::exchange(out.ids, {}),
                std::exchange(out.facts, {}),
                std::get<ir::FrozenInput>(transfer::move(wire)),
                transfer::move(raw),
                out.leading};
    }
};
// The resident already owns the fixed preamble. It is passed directly as
// a sealed batch, not serialized by a facade or selected from legacy
// metadata on each compact request.
template <class CheckWindow>
inline FrozenCompactInput
project_owned_frozen_compact(FrozenSpanPin pin, ir::MessageBatch preamble, bool require_full_cut,
                             CheckWindow check_window, bool canonical_regions,
                             HistoricalArtifactProjection artifacts) {
    if (!pin.value || !preamble)
        return {{TableCode::invalid, "missing native compact source or preamble"}};
    auto count = preamble->size();
    for (auto turn = pin.value->turns.cbegin(); turn != pin.value->turns.cend(); ++turn) {
        if (!turn->header)
            return {{TableCode::invalid, "compact source header unavailable"}};
        if (turn->messages.size() > std::numeric_limits<std::size_t>::max() - count)
            return {{TableCode::exhausted, "compact source size overflow"}};
        count += turn->messages.size();
    }
    CompactInputBuilder builder(artifacts);
    builder.reserve(count);
    for (std::size_t i = 0; i < preamble->size(); ++i)
        if (auto status = builder.append(preamble, i, true); !status)
            return {status};
    for (auto turn = pin.value->turns.cbegin(); turn != pin.value->turns.cend(); ++turn)
        if (auto status =
                builder.append_turn(&turn->header->metadata, turn->messages, CompactSide::source,
                                    check_window, turn->header->state != TurnState::active);
            !status)
            return {status};
    // The archive proof covers the physical span. The model projection
    // accounts separately for messages suppressed by existing visibility rules.
    auto hidden = builder.hidden_count();
    auto out = builder.finish();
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
        if (std::holds_alternative<ir::Error>(regions))
            return {table_error(std::get<ir::Error>(transfer::move(regions)))};
        return {{},
                std::exchange(out.ids, {}),
                std::exchange(out.facts, {}),
                std::get<ir::FrozenInput>(transfer::move(regions)),
                std::exchange(out.raw, {}),
                out.leading};
    }
    return out;
}
template <class CheckWindow>
inline FrozenCompactInput project_owned_frozen_compact(FrozenSpanPin pin, ir::MessageBatch preamble,
                                                       bool require_full_cut,
                                                       CheckWindow check_window) {
    return project_owned_frozen_compact(transfer::move(pin), transfer::move(preamble),
                                        require_full_cut, transfer::move(check_window), false,
                                        HistoricalArtifactProjection::refuse);
}

template <class CheckWindow>
inline FrozenCompactInput project_frozen_compact(FrozenSpanPin pin, std::string fallback_stable,
                                                 bool require_full_cut, CheckWindow check_window) {
    if (!pin.value)
        return {{TableCode::invalid, "missing frozen compact source"}};
    ir::Json const* stable = nullptr;
    for (auto turn = pin.value->turns.cbegin(); turn != pin.value->turns.cend(); ++turn) {
        if (!turn->header)
            return {{TableCode::invalid, "compact source header unavailable"}};
        auto const* meta = &turn->header->metadata;
        auto context = meta->find("prompt_context_state");
        if (context == meta->end())
            continue;
        if (!context->is_object())
            return {{TableCode::unsupported, "legacy compact context"}};
        auto preamble = context->find("stable");
        if (preamble != context->end() && visibility::truthy(&*preamble))
            stable = &*preamble;
    }
    ir::Json fallback;
    if (!stable) {
        auto parsed = ir::parse_json(fallback_stable);
        if (std::holds_alternative<ir::Error>(parsed))
            return {table_error(std::get<ir::Error>(transfer::move(parsed)))};
        wire_json::replace(&fallback, std::get<ir::Json>(transfer::move(parsed)));
        stable = &fallback;
    }
    auto decoded = ir::decode_messages(*stable);
    if (std::holds_alternative<ir::Error>(decoded))
        return {{TableCode::unsupported, "compact preamble requires compatibility decoding"}};
    return project_owned_frozen_compact(transfer::move(pin),
                                        std::get<ir::MessageBatch>(transfer::move(decoded)),
                                        require_full_cut, check_window);
}
struct CompactSuccessorPin {
    flux_foundry::lite_ptr<const FrozenCompactInput> value;
};
struct TableCompactSuccessor {
    TableOutcome outcome{};
    CompactSuccessorPin pin{};
};
struct SuccessorProjection {
    FrozenSpanPin pin;
    CompactInputBuilder builder;
    template <class CheckWindow>
    TableCompactSuccessor build(TurnTable const* table, ir::MessageBatch preamble,
                                CheckWindow check_window) {
        if (!preamble)
            return {{TableCode::invalid, "missing native compact successor preamble"}};

        for (std::size_t i = 0; i < preamble->size(); ++i)
            if (auto status = builder.append(preamble, i, true); !status)
                return {status};
        auto status = table->visit_compact_right(&pin, [this, check_window](auto const* metadata,
                                                                            SubmissionSpan messages,
                                                                            TurnState state) {
            return builder.append_turn(metadata, transfer::move(messages), CompactSide::successor,
                                       check_window, state != TurnState::active);
        });
        if (!status)
            return {status};
        auto input = builder.finish();
        if (!input.outcome)
            return {input.outcome};
        return {{}, {flux_foundry::make_lite_ptr<const FrozenCompactInput>(transfer::move(input))}};
    }
};
template <class CheckWindow>
inline TableCompactSuccessor
project_owned_compact_successor(TurnTable const* table, FrozenSpanPin pin,
                                ir::MessageBatch preamble, CheckWindow check_window) {
    return SuccessorProjection{transfer::move(pin),
                               CompactInputBuilder(table->artifact_projection())}
        .build(table, transfer::move(preamble), check_window);
}
template <class CheckWindow>
inline TableCompactSuccessor project_compact_successor(TurnTable const* table,
                                                       FrozenSpanPin const* pin, std::string stable,
                                                       CheckWindow check_window) {
    auto parsed = ir::parse_json(stable);
    if (std::holds_alternative<ir::Error>(parsed))
        return {table_error(std::get<ir::Error>(transfer::move(parsed)))};
    auto decoded = ir::decode_messages(std::get<ir::Json>(transfer::move(parsed)));
    if (std::holds_alternative<ir::Error>(decoded))
        return {table_error(std::get<ir::Error>(transfer::move(decoded)))};
    return project_owned_compact_successor(
        table, *pin, std::get<ir::MessageBatch>(transfer::move(decoded)), check_window);
}
using CompactJsonRead = lease::access::shared_access<ir::Json const>;
using CompactPrefixRef = std::optional<CompactJsonRead>;
inline std::optional<ir::Json> copy_compact_prefix(CompactPrefixRef prefix) {
    if (!prefix)
        return {};
    return prefix->clone();
}
inline TableOutcome attach_compact_output(ir::Replay* replay, CompactJsonRead output,
                                          CompactPrefixRef prefix,
                                          model::replay::CompactMarkerPin marker) {
    auto owned_prefix = copy_compact_prefix(transfer::move(prefix));
    auto error = model::replay::materialize_compact_payload(
        &replay->payload, [output = transfer::move(output)] { return output.clone(); },
        transfer::move(owned_prefix), transfer::move(marker), replay->endpoint_id,
        replay->model_id);
    if (error)
        return table_error(*error);
    return {};
}
template <class CheckWindow>
inline TurnResult decode_pinned_compact_turn(std::string_view payload, CompactJsonRead output,
                                             CheckWindow check_window, CompactPrefixRef prefix,
                                             model::replay::CompactMarkerPin marker) {
    auto parsed = ir::parse_json(payload);
    if (std::holds_alternative<ir::Error>(parsed))
        return table_error(std::get<ir::Error>(transfer::move(parsed)));
    auto turn = std::get<ir::Json>(transfer::move(parsed));
    auto items = turn.find("messages");
    if (items == turn.end() || !items->is_array() || items->size() != 1 ||
        !items->front().contains("replay"))
        return TableOutcome{TableCode::schema, "invalid compact install message"};
    auto* replay = &items->front().at("replay");
    if (!replay->contains("payload"))
        return TableOutcome{TableCode::schema, "missing compact install replay"};
    auto owned_prefix = copy_compact_prefix(transfer::move(prefix));
    auto error = model::replay::attach_compact_envelope(
        replay, [output = transfer::move(output)] { return output.clone(); },
        transfer::move(owned_prefix), transfer::move(marker));
    if (error)
        return table_error(*error);
    auto decoded = decode_turn_fields(transfer::move(turn));
    if (auto* seed = std::get_if<DecodedTurn>(&decoded)) {
        auto const* msg = seed->value.messages->front();
        if (seed->value.state != TurnState::settled || msg->role != ir::Role::assistant ||
            msg->semantic_kind != "runtime_context_summary" ||
            msg->instruction_scope != ir::Scope::persistent || !msg->parts.empty() ||
            !msg->replay || msg->replay->source_payload || !check_window(&*msg->replay))
            return TableOutcome{TableCode::schema, "invalid native compact install window"};
    }
    return decoded;
}
template <class CheckWindow>
inline FrozenCompactInput
insert_compact_seed(CompactSuccessorPin pin, std::string payload, CheckWindow check_window,
                    std::optional<CompactJsonRead> output, CompactPrefixRef prefix,
                    model::replay::CompactMarkerPin marker) {
    if (!pin.value)
        return {{TableCode::invalid, "missing compact successor"}};
    auto parsed = ir::parse_json(payload);
    if (std::holds_alternative<ir::Error>(parsed))
        return {table_error(std::get<ir::Error>(transfer::move(parsed)))};
    auto decoded = ir::decode_message(std::get<ir::Json>(transfer::move(parsed)));
    if (std::holds_alternative<ir::Error>(decoded))
        return {table_error(std::get<ir::Error>(transfer::move(decoded)))};
    auto message = std::get<ir::Message>(transfer::move(decoded));
    if (output) {
        if (!message.replay)
            return {{TableCode::schema, "missing compact successor replay"}};
        if (auto status = attach_compact_output(&*message.replay, *transfer::move(output),
                                                transfer::move(prefix), transfer::move(marker));
            !status)
            return {status};
    }
    if (message.role != ir::Role::assistant || message.semantic_kind != "conversation_continuity" ||
        !message.replay || message.instruction_scope != ir::Scope::persistent ||
        !message.parts.empty() || !check_window(&*message.replay))
        return {{TableCode::schema, "invalid compact successor seed"}};
    auto const* prior = &*pin.value;
    FrozenCompactInput next{{}, prior->ids, prior->facts};
    auto normalized = TurnTable::wire_needs_normalization(&message, &next.facts);
    if (std::holds_alternative<TableOutcome>(normalized))
        return {std::get<TableOutcome>(transfer::move(normalized))};
    next.leading = prior->leading;

    next.ids.insert(next.ids.begin() + static_cast<std::ptrdiff_t>(next.leading),
                    message.message_id);
    std::vector<ir::Message> single;
    single.push_back(transfer::move(message));
    auto batch = ir::NativeValues::seal_messages(transfer::move(single));
    if (std::holds_alternative<ir::Error>(batch))
        return {table_error(std::get<ir::Error>(transfer::move(batch)))};
    auto raw = ir::NativeValues::insert_input(prior->raw, prior->leading,
                                              std::get<ir::MessageBatch>(transfer::move(batch)));
    if (std::holds_alternative<ir::Error>(raw))
        return {table_error(std::get<ir::Error>(transfer::move(raw)))};
    auto logical = std::get<ir::FrozenInput>(transfer::move(raw));
    auto wire = prior->wire != prior->raw || std::get<bool>(normalized)
                    ? ir::NativeValues::model_input(logical)
                    : ir::Result<ir::FrozenInput>(logical);
    if (std::holds_alternative<ir::Error>(wire))
        return {table_error(std::get<ir::Error>(transfer::move(wire)))};
    return {{},
            std::exchange(next.ids, {}),
            std::exchange(next.facts, {}),
            std::get<ir::FrozenInput>(transfer::move(wire)),
            transfer::move(logical),
            next.leading};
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
    flux_foundry::lite_ptr<const ir::Json> prefix{};
    model::replay::CompactMarkerPin marker{};
};
struct HistoryRanges {
    std::vector<std::variant<HistoryRange, AuthoredHistoryRange, PinnedHistoryMessage>> values;
};
inline ir::Result<ir::MessageBatch>
decode_pinned_history_message(ir::Json shell, PinnedHistoryMessage const* pins) {
    auto decoded = model::replay::decode_pinned_message(
        transfer::move(shell),
        {pins->parts, pins->replay, pins->compact, pins->prefix, pins->marker});
    if (std::holds_alternative<ir::Error>(decoded))
        return std::get<ir::Error>(transfer::move(decoded));
    auto message = std::get<ir::Message>(transfer::move(decoded));
    std::vector<ir::Message> values;
    values.push_back(transfer::move(message));
    return ir::NativeValues::seal_messages(transfer::move(values));
}

inline bool same_range_message(ir::MessageView a, ir::MessageView b) noexcept {
    using namespace submission_detail;
    if (a.message_id != b.message_id || a.role != b.role || a.state != b.state ||
        a.semantic_kind != b.semantic_kind || a.prompt_region != b.prompt_region ||
        a.instruction_scope != b.instruction_scope || !a.same_model_controls(b))
        return false;
    if (a.replay != b.replay)
        return false;
    if (a.replay && !a.same_replay_storage(b) && !a.read_replay([b = &b](ir::Replay const* left) {
            return b->read_replay([left](ir::Replay const* right) {
                return replay_equal_with(&*left, &*right, frozen_json_equal);
            });
        }))
        return false;
    if (a.parts.size() != b.parts.size())
        return false;
    if (a.parts.data() == b.parts.data())
        return true;
    for (std::size_t i = 0; i < a.parts.size(); ++i)
        if (!part_equal_with(&a.parts[i], &b.parts[i], frozen_json_equal))
            return false;
    return true;
}
// The cold reader receives exact coextensive raw/wire slices. The native
// route only receives IDs, admission facts and immutable owner pins.
// Region overlays are checked as part of slice identity, not message copies.
struct RangeComposition {
    HistoryRanges selected;
    FrozenCompactInput compose() && {
        std::vector<ir::InputRange> raw_ranges, wire_ranges;
        raw_ranges.reserve(selected.values.size());
        wire_ranges.reserve(selected.values.size());
        bool share_views = true;
        for (auto item = selected.values.begin(); item != selected.values.end(); ++item) {
            if (auto* range = std::get_if<HistoryRange>(&*item)) {
                share_views &= range->raw == range->wire;
                raw_ranges.push_back(
                    {std::exchange(range->raw, {}), range->first, range->count, range->region});
                wire_ranges.push_back(
                    {std::exchange(range->wire, {}), range->first, range->count, range->region});
                continue;
            }
            if (auto* pinned = std::get_if<PinnedHistoryMessage>(&*item)) {
                auto parsed = ir::parse_json(pinned->raw);
                if (std::holds_alternative<ir::Error>(parsed))
                    return {table_error(std::get<ir::Error>(transfer::move(parsed)))};
                auto shell = std::get<ir::Json>(transfer::move(parsed));
                std::optional<ir::Json> alternate;
                bool model_view = false;
                if (pinned->raw != pinned->wire) {
                    auto wire = ir::parse_json(pinned->wire);
                    if (std::holds_alternative<ir::Error>(wire))
                        return {table_error(std::get<ir::Error>(transfer::move(wire)))};
                    alternate.emplace(std::get<ir::Json>(transfer::move(wire)));
                    // A standard metadata-only projection needs no second native body.
                    // Compare only the authored shells before admitting native payloads.
                    if (shell.is_object() && alternate->is_object()) {
                        auto rm = shell.find("metadata"), wm = alternate->find("metadata");
                        if (rm != shell.end() && wm != alternate->end() && rm->is_object() &&
                            wm->is_object()) {
                            auto projected =
                                ir::MetadataView(lease::access::make_ro(std::as_const(*rm)),
                                                 ir::MetadataSelection::model)
                                    .materialize();
                            if (submission_detail::frozen_json_equal(&projected, &*wm)) {
                                auto raw_fields = shell, wire_fields = *alternate;
                                raw_fields.erase("metadata");
                                wire_fields.erase("metadata");
                                model_view =
                                    submission_detail::frozen_json_equal(&raw_fields, &wire_fields);
                            }
                        }
                    }
                }
                auto raw = decode_pinned_history_message(transfer::move(shell), &*pinned);
                if (std::holds_alternative<ir::Error>(raw))
                    return {table_error(std::get<ir::Error>(transfer::move(raw)))};
                auto logical = std::get<ir::MessageBatch>(transfer::move(raw));
                raw_ranges.push_back({logical, 0, 1, {}});
                if (!alternate)
                    wire_ranges.push_back({logical, 0, 1, {}});
                else if (model_view) {
                    auto range = ir::MessageSlice::select(logical, 0, 1);
                    if (std::holds_alternative<ir::Error>(range))
                        return {table_error(std::get<ir::Error>(transfer::move(range)))};
                    auto frozen = ir::NativeValues::seal_input(
                        {std::get<ir::MessageSlice>(transfer::move(range))});
                    if (std::holds_alternative<ir::Error>(frozen))
                        return {table_error(std::get<ir::Error>(transfer::move(frozen)))};
                    auto wire = ir::NativeValues::model_input(
                        std::get<ir::FrozenInput>(transfer::move(frozen)));
                    if (std::holds_alternative<ir::Error>(wire))
                        return {table_error(std::get<ir::Error>(transfer::move(wire)))};
                    wire_ranges.push_back(
                        {std::get<ir::FrozenInput>(transfer::move(wire)), 0, 1, {}});
                    share_views = false;
                } else {
                    auto wire = decode_pinned_history_message(*transfer::move(alternate), &*pinned);
                    if (std::holds_alternative<ir::Error>(wire))
                        return {table_error(std::get<ir::Error>(transfer::move(wire)))};
                    wire_ranges.push_back(
                        {std::get<ir::MessageBatch>(transfer::move(wire)), 0, 1, {}});
                    share_views = false;
                }
                continue;
            }
            auto* authored = &std::get<AuthoredHistoryRange>(*item);
            auto decode = [](std::string_view payload) -> ir::Result<ir::MessageBatch> {
                auto json = ir::parse_json(payload);
                if (std::holds_alternative<ir::Error>(json))
                    return std::get<ir::Error>(transfer::move(json));
                return ir::decode_messages(std::get<ir::Json>(transfer::move(json)));
            };
            auto raw = decode(authored->raw);
            if (std::holds_alternative<ir::Error>(raw))
                return {table_error(std::get<ir::Error>(transfer::move(raw)))};
            auto logical = std::get<ir::MessageBatch>(transfer::move(raw));
            auto wire = authored->raw == authored->wire ? ir::Result<ir::MessageBatch>(logical)
                                                        : decode(authored->wire);
            if (std::holds_alternative<ir::Error>(wire))
                return {table_error(std::get<ir::Error>(transfer::move(wire)))};
            auto mapped = std::get<ir::MessageBatch>(transfer::move(wire));
            share_views &= logical == mapped;
            if (logical->size() != mapped->size())
                return {{TableCode::invalid, "authored history range extent mismatch"}};
            raw_ranges.push_back({logical, 0, logical->size(), {}});
            wire_ranges.push_back({mapped, 0, mapped->size(), {}});
        }
        auto raw = ir::NativeValues::compose_input(transfer::move(raw_ranges));
        if (std::holds_alternative<ir::Error>(raw))
            return {table_error(std::get<ir::Error>(transfer::move(raw)))};
        auto wire = share_views ? ir::Result<ir::FrozenInput>(std::get<ir::FrozenInput>(raw))
                                : ir::NativeValues::compose_input(transfer::move(wire_ranges));
        if (std::holds_alternative<ir::Error>(wire))
            return {table_error(std::get<ir::Error>(transfer::move(wire)))};
        FrozenCompactInput out{{},
                               {},
                               {},
                               std::get<ir::FrozenInput>(transfer::move(wire)),
                               std::get<ir::FrozenInput>(transfer::move(raw))};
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
                    if (!same_range_message(message,
                                            original[static_cast<std::ptrdiff_t>(position++)]))
                        return {{TableCode::invalid, "history range semantic identity mismatch"}};
                }
                if (message.state != ir::State::complete || !seen.insert(message.message_id).second)
                    return {{TableCode::invalid,
                             "history range contains unclosed or duplicate message"}};
                if (out.leading == out.ids.size() &&
                    (message.role == ir::Role::system || message.role == ir::Role::developer))
                    ++out.leading;
                out.ids.emplace_back(message.message_id);
                out.facts.effort_update |= message.has_effort_update();
                out.facts.scoped_instruction |=
                    message.instruction_scope == ir::Scope::next_user_message;
                if (message.replay)
                    message.read_replay([facts = &out.facts](ir::Replay const* replay) {
                        facts->replay_bindings.insert(
                            {replay->shape.value, replay->endpoint_id, replay->model_id});
                        facts->native_window |= replay->payload.contains("_pal_compaction");
                    });
                for (auto part = message.parts.begin(); part != message.parts.end(); ++part) {
                    out.facts.image |= std::holds_alternative<ir::Image>(*part);
                    out.facts.unbound_reasoning |=
                        std::holds_alternative<ir::Reasoning>(*part) && !message.replay;
                }
            }
        }
        auto raw_active = ir::NativeValues::as_active_input(out.raw);
        if (std::holds_alternative<ir::Error>(raw_active))
            return {table_error(std::get<ir::Error>(transfer::move(raw_active)))};
        auto wire_active = share_views ? raw_active : ir::NativeValues::as_active_input(out.wire);
        if (std::holds_alternative<ir::Error>(wire_active))
            return {table_error(std::get<ir::Error>(transfer::move(wire_active)))};
        return {{},
                std::exchange(out.ids, {}),
                std::exchange(out.facts, {}),
                std::exchange(out.wire, {}),
                std::exchange(out.raw, {}),
                out.leading,
                std::get<ir::ActiveInput>(transfer::move(wire_active)),
                std::get<ir::ActiveInput>(transfer::move(raw_active))};
    }
};
inline FrozenCompactInput compose_history_ranges(HistoryRanges selected) {
    return RangeComposition{transfer::move(selected)}.compose();
}
struct CompactEncoding {
    ir::Json encoded = ir::Json::array();
    TableOutcome append(ir::MessageRange messages) {
        for (auto message : messages) {
            auto value = ir::encode_message(message);
            if (std::holds_alternative<ir::Error>(value))
                return table_error(std::get<ir::Error>(transfer::move(value)));
            encoded.push_back(std::get<ir::Json>(transfer::move(value)));
        }
        return {};
    }
    TableRead finish(TableOutcome status) {
        if (!status)
            return {status, {}};
        return {{}, encoded.dump()};
    }
};
struct CompactConversationIds {
    std::vector<std::string> ids;
    TableOutcome append(ir::MessageRange messages) {
        for (auto m : messages)
            if (m.role != ir::Role::developer && m.role != ir::Role::system)
                ids.emplace_back(m.message_id);
        return {};
    }
    TableIdRange finish(TableOutcome status) {
        return {status, ids.size(), std::exchange(ids, {})};
    }
};
template <class Sink> struct CompactReader {
    CompactInputView view;
    Sink sink{};
    TableOutcome project() {
        if (auto batch = std::get_if<ir::MessageBatch>(&view); batch && *batch)
            return sink.append(ir::MessageRange(*batch));
        if (auto input = std::get_if<ir::FrozenInput>(&view); input && *input) {
            for (auto slice : (*input)->slices())
                if (auto status = sink.append(slice.messages()); !status)
                    return status;
            return {};
        }
        return {TableCode::invalid, "missing compact input"};
    }
    auto read() && {
        auto status = project();
        return sink.finish(status);
    }
};
inline TableRead read_compact_input(CompactInputView view) {
    return CompactReader<CompactEncoding>{transfer::move(view)}.read();
}
inline TableIdRange compact_input_conversation_ids(CompactInputView view) {
    return CompactReader<CompactConversationIds>{transfer::move(view)}.read();
}
} // namespace pal::native_v1::history
