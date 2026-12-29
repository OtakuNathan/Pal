#pragma once
#include "frozen_compact_input.hpp"
#include "../history/checkpoint_recovery.hpp"
#include "../persistence/journal.hpp"
#include "../history/frozen_archive.hpp"
#include "../history/warm_suffix.hpp"
#include "../model/replay_guard.hpp"
#include "../execution/owner_cell.hpp"
namespace portal::pal_live {
inline auto plan_warm_suffix(::pal::native_v1::history::warm_suffix::Input input) {
    return ::pal::native_v1::history::warm_suffix::plan(std::move(input));
}

inline ::pal::native_v1::history::cold_record::RecoveryReferences
read_cold_recovery_references(::pal::native_v1::persistence::PackedValue input) {
    return ::pal::native_v1::history::read_packed_recovery_references(std::move(input.bytes));
}
inline ::pal::native_v1::history::TableRead
read_tool_references(::pal::native_v1::history::ToolReferencePin pin) {
    return ::pal::native_v1::history::read_tool_reference_facts(std::move(pin));
}
inline ::pal::native_v1::history::TableRead
read_selected_turn(::pal::native_v1::history::TableSelectionPin pin) {
    if (!pin.owner || !pin.owner->here())
        return {{::pal::native_v1::history::TableCode::wrong_owner, "foreign turn owner"}, {}};
    if (!pin.value)
        return {{::pal::native_v1::history::TableCode::invalid, "empty selected turn pin"}, {}};
    return ::pal::native_v1::history::encode_turn(&*pin.value);
}
inline ::pal::native_v1::history::TableRead
read_selected_metadata(::pal::native_v1::history::TableSelectionPin pin) {
    using namespace ::pal::native_v1::history;
    if (!pin.owner || !pin.owner->here())
        return {{TableCode::wrong_owner, "foreign turn owner"}, {}};
    if (!pin.value)
        return {{TableCode::invalid, "empty selected turn pin"}, {}};
    return {{}, pin.value->conversation.export_fields(pin.value->metadata).dump()};
}
inline ::pal::native_v1::history::TableRead
read_selected_message(::pal::native_v1::history::TableSelectionPin pin,
                      ::pal::native_v1::history::TableNumber position) {
    using namespace ::pal::native_v1::history;
    if (!pin.owner || !pin.owner->here())
        return {{TableCode::wrong_owner, "foreign turn owner"}, {}};
    if (!pin.value || position.value >= pin.value->messages->size())
        return {{TableCode::invalid, "invalid selected message position"}, {}};
    auto encoded = ::pal::native_v1::ir::encode_message((*pin.value->messages)[position.value]);
    if (auto* e = std::get_if<::pal::native_v1::ir::Error>(&encoded))
        return {table_error(*e), {}};
    return {{}, std::get<::pal::native_v1::ir::Json>(encoded).dump()};
}
// Detached raw seed pin is read only if a compatibility consumer
// explicitly asks for its body, never during native advice preparation.
inline ::pal::native_v1::history::TableRead
read_control_seed(::pal::native_v1::ir::MessageBatch value) {
    using namespace ::pal::native_v1::history;
    namespace ir = ::pal::native_v1::ir;
    if (!value || value->size() != 1)
        return {{TableCode::invalid, "invalid detached control message"}, {}};
    auto const& message = value->front();
    auto* identity = std::get_if<std::string>(&message.owner.conversation.continuity_id);
    if (!identity || identity->empty() ||
        (message.semantic_kind != "conversation_continuity" && message.role != ir::Role::user))
        return {{TableCode::invalid, "invalid detached control continuity"}, {}};
    auto encoded = ir::encode_message(&value->front());
    if (auto* error = std::get_if<ir::Error>(&encoded))
        return {table_error(*error), {}};
    return {{}, std::get<ir::Json>(encoded).dump()};
}
inline ::pal::native_v1::history::TableRead
read_submission(::pal::native_v1::history::SubmissionPin pin) {
    using namespace ::pal::native_v1::history;
    namespace ir = ::pal::native_v1::ir;
    if (!pin.owner || !pin.owner->here())
        return {{TableCode::wrong_owner, "foreign submission owner"}, {}};
    if (!pin.value)
        return {{TableCode::invalid, "missing submission pin"}, {}};
    auto values = ir::Json::array();
    for (auto const& span : pin.value->spans)
        for (std::size_t i = 0; i < span.size(); ++i) {
            auto encoded = ir::encode_message(span.at(i));
            if (auto* error = std::get_if<ir::Error>(&encoded))
                return {table_error(*error), {}};
            values.push_back(std::move(std::get<ir::Json>(encoded)));
        }
    return {{}, values.dump()};
}
bool stamp_printable(std::uint32_t scalar) noexcept;
using ::pal::native_v1::history::complete_frozen_source;
using ::pal::native_v1::history::read_frozen_ids;
inline auto project_frozen_compact(::pal::native_v1::history::FrozenSpanPin pin, std::string stable,
                                   bool require_full_cut) {
    return ::pal::native_v1::history::project_frozen_compact(
        std::move(pin), std::move(stable), require_full_cut,
        ::pal::native_v1::model::replay::window_schema);
}
inline auto insert_compact_seed(::pal::native_v1::history::CompactSuccessorPin pin,
                                std::string payload) {
    return ::pal::native_v1::history::insert_compact_seed(
        std::move(pin), std::move(payload), ::pal::native_v1::model::replay::window_schema, {}, {},
        {});
}
// Both the legacy prefix and the sealed marker retain their immutable owner pins.
struct CompactSeedPins {
    ::pal::native_v1::model::replay::CompactOutputPin output;
    flux_foundry::lite_ptr<const ::pal::native_v1::ir::Json> prefix;
    ::pal::native_v1::model::replay::CompactMarkerPin marker{};
    ::pal::native_v1::history::CompactPrefixRef prefix_view() const noexcept {
        if (prefix)
            return lease::access::make_ro(*prefix);
        return {};
    }
};
inline auto insert_pinned_compact_seed(::pal::native_v1::history::CompactSuccessorPin pin,
                                       std::string envelope, CompactSeedPins pins) {
    if (!pins.output.value)
        return ::pal::native_v1::history::FrozenCompactInput{
            {::pal::native_v1::history::TableCode::invalid, "missing compact output pin"}};
    return ::pal::native_v1::history::insert_compact_seed(
        std::move(pin), std::move(envelope), ::pal::native_v1::model::replay::window_schema,
        lease::access::make_ro(*pins.output.value), pins.prefix_view(), std::move(pins.marker));
}
using ::pal::native_v1::history::read_compact_input;
using ::pal::native_v1::history::read_frozen_compact_refs;
using ::pal::native_v1::history::compact_input_conversation_ids;
using ::pal::native_v1::history::compose_history_ranges;
using ::pal::native_v1::history::read_frozen_turn;
using ::pal::native_v1::history::read_frozen_archive;
using ::pal::native_v1::history::read_reset_recovery;
using ::pal::native_v1::history::read_diagnostic_right;
struct HistorySelectionIdentity {
    ::pal::native_v1::history::TableSelection selection;
    ::pal::native_v1::history::TableSummaryIdentity identity;
    std::optional<::pal::native_v1::history::SelectedSeedFacts> seed_facts;
    explicit HistorySelectionIdentity(::pal::native_v1::history::TableOutcome failure)
        : selection{failure}, identity{std::move(failure)} {}
    HistorySelectionIdentity(::pal::native_v1::history::TableSelection result,
                             ::pal::native_v1::history::TableSummaryIdentity summary,
                             std::optional<::pal::native_v1::history::SelectedSeedFacts> facts)
        : selection(std::move(result)), identity(std::move(summary)), seed_facts(std::move(facts)) {
    }
};
class HistoryTable {
    using Table = ::pal::native_v1::history::TurnTable;
    using TableNumber = ::pal::native_v1::history::TableNumber;
    using TurnInputs = ::pal::native_v1::history::TurnInputs;
    using Outcome = ::pal::native_v1::history::TableOutcome;
    ::pal::native_v1::execution::OwnerCell<Table> table_;
    const std::thread::id owner_ = std::this_thread::get_id();

    template <class F> auto read_owner(F fn) const {
        using R = std::invoke_result_t<F, Table const&>;
        if (owner_ != std::this_thread::get_id())
            return R{
                Outcome{::pal::native_v1::history::TableCode::wrong_owner, "foreign turn owner"}};
        return table_.read(std::move(fn));
    }
    template <class F> auto write_owner(F fn) {
        using R = std::invoke_result_t<F, Table&>;
        if (owner_ != std::this_thread::get_id()) {
            if constexpr (std::is_same_v<R, Outcome>)
                return Outcome{::pal::native_v1::history::TableCode::wrong_owner,
                               "foreign turn owner"};
            else
                return R{Outcome{::pal::native_v1::history::TableCode::wrong_owner,
                                 "foreign turn owner"}};
        }
        return table_.write(std::move(fn));
    }

  public:
    explicit HistoryTable(TableNumber initial) : table_(initial) {}
    auto checkpoint(::pal::native_v1::history::CheckpointCursor prior) {
        return write_owner([prior = std::move(prior)](Table& table) mutable {
            return table.checkpoint(std::move(prior));
        });
    }
    auto checkpoint_reset_archive(
        ::pal::native_v1::persistence::archive_reference::ResetRequest request) {
        return write_owner([request = std::move(request)](Table& table) mutable {
            return table.checkpoint_reset_archive(std::move(request));
        });
    }
    auto checkpoint_archive(::pal::native_v1::history::CheckpointCursor prior,
                            bool identities_only) {
        return write_owner([prior = std::move(prior), identities_only](Table& table) mutable {
            return table.checkpoint_archive(std::move(prior), identities_only);
        });
    }
    auto restored_cut_extent(TableNumber position, bool include_boundary) const {
        return read_owner([position, include_boundary](Table const& table) {
            return table.restored_cut_extent(position, include_boundary);
        });
    }
    auto prepare_restored_root(TurnInputs original, std::string payload) const {
        return read_owner([original = std::move(original),
                           payload = std::move(payload)](Table const& table) mutable {
            return table.prepare_restored_root(std::move(original), std::move(payload));
        });
    }
    auto index_range(::pal::native_v1::history::RecordRange range) const {
        return read_owner([range](Table const& table) { return table.index_range(range); });
    }
    auto summary_identity() const {
        return read_owner([](Table const& table) { return table.summary_identity(); });
    }
    auto read_summary(std::string turn, std::string source, TableNumber expected) const {
        return read_owner([turn = std::move(turn), source = std::move(source),
                           expected](Table const& table) mutable {
            return table.read_summary(std::move(turn), std::move(source), expected);
        });
    }
    auto index() const {
        return read_owner([](Table const& table) { return table.index(); });
    }
    auto view_context(std::string const& id, TableNumber token, bool settled) const {
        return read_owner([&id, token, settled](Table const& table) {
            return table.view_context(id, token, settled);
        });
    }
    auto round_safety(std::string const& id) const {
        return read_owner([&id](Table const& table) { return table.round_safety(id); });
    }
    auto preamble_batch(std::string const& epoch, TableNumber token) const {
        return read_owner(
            [&epoch, token](Table const& table) { return table.preamble_batch(epoch, token); });
    }
    auto legacy_preamble(std::string const& incarnation, TableNumber generation,
                         TableNumber expected, bool materialize) const {
        return read_owner([&](Table const& table) {
            return table.legacy_preamble(incarnation, generation, expected, materialize);
        });
    }
    auto frozen_preamble(std::string const& epoch, TableNumber known) const {
        return read_owner(
            [&epoch, known](Table const& table) { return table.frozen_preamble(epoch, known); });
    }
    auto latest_effort_pin(::pal::native_v1::history::EffortRoute route) const {
        return read_owner([&route](Table const& table) {
            return table.latest_effort_pin(lease::access::make_ro(std::as_const(route)));
        });
    }
    auto has_effort_update(::pal::native_v1::history::EffortRoute route,
                           bool include_window) const {
        return read_owner([&route, include_window](Table const& table) {
            return table.has_effort_update(lease::access::make_ro(std::as_const(route)),
                                           include_window);
        });
    }
    auto has_successful_tool(std::string const& alias) const {
        return read_owner(
            [&alias](Table const& table) { return table.has_successful_tool(alias); });
    }
    auto is_active(std::string const& id) const {
        return read_owner([&id](Table const& table) { return table.is_active(id); });
    }
    auto prefix_contains_turn(std::string const& id, TableNumber whole, TableNumber intra) const {
        return read_owner([&id, whole, intra](Table const& table) {
            return table.prefix_contains_turn(id, {whole.value, intra.value});
        });
    }
    auto contains_message(std::string const& id, std::string const& identity) const {
        return read_owner(
            [&id, &identity](Table const& table) { return table.contains_message(id, identity); });
    }
    auto initial_snapshot_references() const {
        return read_owner([](Table const& table) { return table.initial_snapshot_references(); });
    }
    auto check_snapshot_epoch(TableNumber expected) const {
        return read_owner(
            [expected](Table const& table) { return table.check_snapshot_epoch(expected); });
    }
    auto compact_result_ids() const {
        return read_owner([](Table const& table) {
            return table.compact_references<::pal::native_v1::ir::ToolResult>();
        });
    }
    auto compact_artifact_ids() const {
        return read_owner([](Table const& table) {
            return table.compact_references<::pal::native_v1::ir::ArtifactRef>();
        });
    }
    auto conversation_membership(::pal::native_v1::history::ConversationKeys keys) const {
        return read_owner(
            [&keys](Table const& table) { return table.conversation_membership(&keys); });
    }
    auto identity_at(TableNumber position) const {
        return read_owner([position](Table const& table) { return table.identity_at(position); });
    }
    auto lookup(std::string const& id) const {
        return read_owner([&id](Table const& table) { return table.lookup(id); });
    }
    auto project_request_seed(std::string const& id, TableNumber token,
                              ::pal::native_v1::history::ProjectionHead head) {
        using Result = ::pal::native_v1::history::TableSeedProjection;
        if (owner_ != std::this_thread::get_id())
            return Result{
                {{::pal::native_v1::history::TableCode::wrong_owner, "foreign turn owner"}}};
        auto cached = table_.read([&id, token, &head](Table const& table) {
            return table.cached_request_seed(id, token, head);
        });
        if (cached)
            return std::move(*cached);
        return write_owner([&id, token, &head](Table& table) {
            return table.project_request_seed(id, token, head, [](auto const* seed) {
                return ::pal::native_v1::history::compact_continuity(
                    seed, ::pal::native_v1::model::replay::window_schema);
            });
        });
    }
    auto project_selected_request_seed(::pal::native_v1::history::SelectedSeedRequest input) {
        return write_owner([input = std::move(input)](Table& table) mutable {
            return table.project_selected_request_seed(std::move(input), [](auto const* seed) {
                return ::pal::native_v1::history::compact_continuity(
                    seed, ::pal::native_v1::model::replay::window_schema);
            });
        });
    }
    auto project_settled(std::string const& id, TableNumber token) {
        using Result = ::pal::native_v1::history::TableProjectionBatch;
        if (owner_ != std::this_thread::get_id())
            return Result{
                {::pal::native_v1::history::TableCode::wrong_owner, "foreign turn owner"}};
        auto cached = table_.read(
            [&id, token](Table const& table) { return table.cached_projection(id, token); });
        if (cached)
            return std::move(*cached);
        return write_owner([&id, token](Table& table) { return table.project_settled(id, token); });
    }
    ::pal::native_v1::history::TableProjectionWithFacts
    project_settled_with_facts(std::string const& id, TableNumber token) {
        return {project_settled(id, token)};
    }
    ::pal::native_v1::history::TableProjectionWithFacts
    project_scoped_settled(std::string const& id, TableNumber token) {
        using namespace ::pal::native_v1::history;
        if (owner_ != std::this_thread::get_id())
            return {TableProjectionBatch{{TableCode::wrong_owner, "foreign turn owner"}}};
        auto cached = table_.read([&id, token](Table const& table) {
            return table.cached_projection(id, token, ProjectionScope::preserve);
        });
        if (cached)
            return {std::move(*cached)};
        return {write_owner([&id, token](Table& table) {
            return table.project_settled(id, token, ProjectionScope::preserve);
        })};
    }
    auto active_record_facts(std::string const& id, TableNumber token) {
        return write_owner([&](Table& table) { return table.active_record(id, token, true); });
    }
    auto generation_effort(std::string const& id, TableNumber token,
                           ::pal::native_v1::history::GenerationEffort policy) const {
        return read_owner([&id, token, policy = std::move(policy)](Table const& table) mutable {
            return table.generation_effort(id, token, std::move(policy));
        });
    }
    auto active_record(std::string const& id, TableNumber token) {
        return write_owner([&id, token](Table& table) { return table.active_record(id, token); });
    }
    auto project_active(std::string const& id, TableNumber token) {
        using Result = ::pal::native_v1::history::TableActiveProjection;
        if (owner_ != std::this_thread::get_id())
            return Result{
                {{::pal::native_v1::history::TableCode::wrong_owner, "foreign turn owner"}}};
        auto cached = table_.read(
            [&id, token](Table const& table) { return table.cached_active_projection(id, token); });
        if (cached)
            return std::move(*cached);
        return write_owner([&id, token](Table& table) { return table.project_active(id, token); });
    }
    auto project_scoped_active(std::string const& id, TableNumber token,
                               std::string const& dynamic_id) {
        using namespace ::pal::native_v1::history;
        using Result = TableActiveProjection;
        if (owner_ != std::this_thread::get_id())
            return Result{{{TableCode::wrong_owner, "foreign turn owner"}}};
        auto cached = table_.read([&](Table const& table) {
            return table.cached_active_projection(id, token, ProjectionScope::preserve, dynamic_id);
        });
        if (cached)
            return std::move(*cached);
        return write_owner([&](Table& table) {
            return table.project_active(id, token, ProjectionScope::preserve, dynamic_id);
        });
    }
    auto promotable(TableNumber whole, TableNumber intra, bool include_active) const {
        return read_owner([whole, intra, include_active](Table const& table) {
            return table.promotable({whole.value, intra.value}, include_active);
        });
    }
    auto submission_candidates(TableNumber whole, TableNumber intra) const {
        return read_owner([whole, intra](Table const& table) {
            return table.submission_candidates({whole.value, intra.value});
        });
    }
    auto prepare_submission(::pal::native_v1::history::SubmissionFence fence,
                            ::pal::native_v1::history::SubmissionIds ids,
                            TableNumber expected) const {
        return read_owner(
            [fence = std::move(fence), ids = std::move(ids), expected](Table const& table) mutable {
                return table.prepare_submission(std::move(fence), std::move(ids), expected.value);
            });
    }
    auto validate_submission(::pal::native_v1::history::SubmissionPin pin,
                             ::pal::native_v1::history::SubmissionFence fence, TableNumber whole,
                             TableNumber intra,
                             ::pal::native_v1::history::SubmissionIds ids) const {
        return read_owner([pin = std::move(pin), fence = std::move(fence), whole, intra,
                           ids = std::move(ids)](Table const& table) mutable {
            return table.validate_submission(std::move(pin), std::move(fence),
                                             {whole.value, intra.value}, std::move(ids));
        });
    }
    auto restrict_compact_cut(::pal::native_v1::history::FrozenSpanPin pin, TableNumber whole,
                              TableNumber intra) const {
        return read_owner([pin = std::move(pin), whole, intra](Table const& table) {
            return table.restrict_compact_cut(pin, {whole.value, intra.value});
        });
    }
    auto project_compact_successor(::pal::native_v1::history::FrozenSpanPin pin,
                                   std::string stable) const {
        return read_owner([&](Table const& table) {
            return ::pal::native_v1::history::project_compact_successor(
                &table, &pin, std::move(stable), ::pal::native_v1::model::replay::window_schema);
        });
    }
    auto capture_mixed_source(TableNumber whole, TableNumber intra, std::string suffix,
                              ::pal::native_v1::history::BorrowedTurnTokens borrowed) const {
        return read_owner([&](Table const& table) {
            return table.capture_mixed_source({whole.value, intra.value}, std::move(suffix),
                                              std::move(borrowed), stamp_printable);
        });
    }
    auto capture_frozen_source(TableNumber whole, TableNumber intra, std::string suffix,
                               ::pal::native_v1::history::BorrowedTurnTokens borrowed) const {
        return read_owner([&](Table const& table) {
            return table.capture_frozen_source({whole.value, intra.value}, std::move(suffix),
                                               std::move(borrowed));
        });
    }
    auto capture_diagnostic_right(TableNumber whole, TableNumber intra) const {
        return read_owner([whole, intra](Table const& table) {
            return table.capture_diagnostic_right({whole.value, intra.value});
        });
    }
    auto capture_frozen_span(TableNumber whole, TableNumber intra, std::string stamp) const {
        return read_owner([whole, intra, stamp = std::move(stamp)](Table const& table) mutable {
            return table.capture_frozen_span({whole.value, intra.value}, std::move(stamp));
        });
    }
    auto validate_frozen_span(::pal::native_v1::history::FrozenSpanPin pin, TableNumber whole,
                              TableNumber intra, std::string stamp) const {
        return read_owner([pin = std::move(pin), whole, intra,
                           stamp = std::move(stamp)](Table const& table) mutable {
            return table.validate_frozen_span(std::move(pin), {whole.value, intra.value}, stamp);
        });
    }
    auto prepare_compact_install(::pal::native_v1::history::FrozenSpanPin pin, TableNumber whole,
                                 TableNumber intra, std::string stamp, std::string seed,
                                 bool references) {
        return write_owner([pin = std::move(pin), whole, intra, stamp = std::move(stamp),
                            seed = std::move(seed), references](Table& table) mutable {
            return table.prepare_compact_install(std::move(pin), {whole.value, intra.value},
                                                 std::move(stamp), std::move(seed), references);
        });
    }
    auto prepare_pinned_compact_install(::pal::native_v1::history::FrozenSpanPin pin,
                                        TableNumber whole, TableNumber intra, std::string stamp,
                                        std::string seed, bool references, CompactSeedPins pins) {
        return write_owner([pin = std::move(pin), whole, intra, stamp = std::move(stamp),
                            seed = std::move(seed), references,
                            pins = std::move(pins)](Table& table) mutable {
            auto decode = [pins = std::move(pins)](
                              std::string_view shell) -> ::pal::native_v1::history::TurnResult {
                if (!pins.output.value)
                    return ::pal::native_v1::history::TableOutcome{
                        ::pal::native_v1::history::TableCode::invalid,
                        "missing compact output pin"};
                return ::pal::native_v1::history::decode_pinned_compact_turn(
                    shell, lease::access::make_ro(*pins.output.value),
                    ::pal::native_v1::model::replay::window_schema, pins.prefix_view(),
                    pins.marker);
            };
            return table.prepare_compact_install(std::move(pin), {whole.value, intra.value},
                                                 std::move(stamp), std::move(seed), references,
                                                 std::move(decode));
        });
    }
    auto select_history(std::string const& input, TableNumber known) {
        using Result = ::pal::native_v1::history::TableSelection;
        if (owner_ != std::this_thread::get_id())
            return Result{
                {::pal::native_v1::history::TableCode::wrong_owner, "foreign turn owner"}};
        auto cached = table_.read(
            [&input, known](Table const& table) { return table.cached_selection(input, known); });
        if (cached)
            return std::move(*cached);
        return write_owner([&input](Table& table) { return table.select_history(input); });
    }
    auto select_scoped_history(std::string const& input, TableNumber known) {
        using namespace ::pal::native_v1::history;
        using Result = TableSelection;
        if (owner_ != std::this_thread::get_id())
            return Result{{TableCode::wrong_owner, "foreign turn owner"}};
        auto cached = table_.read([&input, known](Table const& table) {
            return table.cached_selection(input, known, ProjectionScope::preserve);
        });
        if (cached)
            return std::move(*cached);
        return write_owner([&input](Table& table) {
            return table.select_history(input, ProjectionScope::preserve);
        });
    }
    auto select_history_identity(std::string const& input, TableNumber known, bool preserve) {
        using namespace ::pal::native_v1::history;
        if (owner_ != std::this_thread::get_id())
            return HistorySelectionIdentity{Outcome{TableCode::wrong_owner, "foreign turn owner"}};
        auto scope = preserve ? ProjectionScope::preserve : ProjectionScope::ordinary;
        auto cached = table_.read(
            [&input, known, scope](Table const& table) -> std::optional<HistorySelectionIdentity> {
                auto selection = table.cached_selection(input, known, scope);
                if (!selection)
                    return {};
                return HistorySelectionIdentity{
                    std::move(*selection), table.summary_identity(), {}};
            });
        if (cached)
            return std::move(*cached);
        return write_owner([&input, scope](Table& table) {
            auto selection = table.select_history(input, scope);
            auto facts = table.selected_seed_facts(selection.token, scope);
            return HistorySelectionIdentity{std::move(selection), table.summary_identity(),
                                            std::move(facts)};
        });
    }
    auto control_selection(TableNumber token) const {
        return read_owner([token](Table const& table) { return table.control_selection(token); });
    }
    auto control_projection(TableNumber token, TableNumber whole, TableNumber intra) {
        return write_owner([token, whole, intra](Table& table) {
            return table.control_projection(
                token, {whole.value, intra.value}, [](auto const* seed) {
                    return ::pal::native_v1::history::compact_continuity(
                        seed, ::pal::native_v1::model::replay::window_schema);
                });
        });
    }
    auto read(std::string const& id, TableNumber token) {
        return write_owner([&id, token](Table& table) { return table.read(id, token); });
    }
    auto open_round(std::string const& id) const {
        return read_owner([&id](Table const& table) { return table.open_round(id); });
    }
    auto read_boundary(std::string const& id, TableNumber token, TableNumber count,
                       bool prefix) const {
        return read_owner([&id, token, count, prefix](Table const& table) {
            return table.read_boundary(id, token, count, prefix);
        });
    }
    auto read_base(std::string const& id, TableNumber token) const {
        return read_owner([&id, token](Table const& table) { return table.read_base(id, token); });
    }
    auto read_round(std::string const& id, TableNumber token) const {
        return read_owner([&id, token](Table const& table) { return table.read_round(id, token); });
    }
    auto stream_delta(std::string const& id, std::string message_id, TableNumber sequence,
                      ::pal::native_v1::ir::AssistantDeltaRef delta, std::string timestamp) {
        return write_owner([&id, message_id = std::move(message_id), sequence,
                            delta = std::move(delta),
                            timestamp = std::move(timestamp)](Table& table) mutable {
            return table.stream_delta(id, std::move(message_id), sequence, std::move(delta),
                                      std::move(timestamp));
        });
    }
    auto stream_response(std::string const& id, ::pal::native_v1::ir::ResponseRef response,
                         bool provisional, std::string timestamp) {
        return write_owner([&id, response = std::move(response), provisional,
                            timestamp = std::move(timestamp)](Table& table) mutable {
            return table.stream_response(id, std::move(response), provisional,
                                         std::move(timestamp));
        });
    }
    auto stream_delta_owned(std::string id, std::string message_id, TableNumber sequence,
                            ::pal::native_v1::ir::AssistantDeltaRef delta, std::string timestamp) {
        return write_owner([&](Table& table) {
            return table.stream_delta<true>(id, std::move(message_id), sequence, std::move(delta),
                                            std::move(timestamp));
        });
    }
    auto stream_response_owned(std::string id, ::pal::native_v1::ir::ResponseRef response,
                               bool provisional, std::string timestamp) {
        return write_owner([&](Table& table) {
            return table.stream_response<true>(id, std::move(response), provisional,
                                               std::move(timestamp));
        });
    }
    auto stream_assistant_owned(std::string id, std::string payload) {
        return write_owner([&](Table& table) { return table.stream_assistant<true>(id, payload); });
    }
    auto stream_assistant(std::string const& id, std::string const& payload) {
        return write_owner(
            [&id, &payload](Table& table) { return table.stream_assistant(id, payload); });
    }
    auto prepare_prompt_plan(std::string const& id,
                             ::pal::native_v1::history::PromptPlanInput input, bool references) {
        return write_owner([&id, input = std::move(input), references](Table& table) mutable {
            return table.prepare_prompt_plan(id, std::move(input), references);
        });
    }
    auto prepare_context(std::string const& id, ::pal::native_v1::history::ContextAppend input,
                         bool references) {
        return write_owner([&id, input = std::move(input), references](Table& table) mutable {
            return table.prepare_context(id, std::move(input), references);
        });
    }
    auto prepare_opening(std::string const& id, ::pal::native_v1::history::OpeningInput input,
                         bool references) {
        return write_owner([&id, input = std::move(input), references](Table& table) mutable {
            return table.prepare_opening(id, std::move(input), references);
        });
    }
    auto prepare_interjection(std::string const& id,
                              ::pal::native_v1::history::InterjectionAppend input,
                              bool references) {
        return write_owner([&id, input = std::move(input), references](Table& table) mutable {
            return table.prepare_interjection(id, std::move(input), references);
        });
    }
    auto prepare_tool_contexts(std::string const& id, ::pal::native_v1::history::ToolContexts input,
                               bool references) {
        return write_owner([&id, input = std::move(input), references](Table& table) mutable {
            return table.prepare_tool_contexts(id, std::move(input), references);
        });
    }
    auto prepare_continuity_anchor(::pal::native_v1::history::ContinuityAnchorRequest input) {
        return write_owner([input = std::move(input)](Table& table) mutable {
            return table.prepare_continuity_anchor(std::move(input));
        });
    }
    auto prepare_record_action(std::string const& id,
                               ::pal::native_v1::history::RecordAction action, bool references) {
        return write_owner([&id, action = std::move(action), references](Table& table) mutable {
            return table.prepare_record_action(id, std::move(action), references);
        });
    }
    auto prepare_record_rollback(std::string const& id,
                                 ::pal::native_v1::history::RecordRollbackPin pin,
                                 bool references) {
        return write_owner([&id, pin = std::move(pin), references](Table& table) mutable {
            return table.prepare_record_rollback(id, std::move(pin), references);
        });
    }
    auto prepare_tool_result(std::string const& id, std::string message_id,
                             std::string const& payload, std::string timestamp, bool rollback,
                             bool references) {
        return write_owner([&id, message_id = std::move(message_id), &payload,
                            timestamp = std::move(timestamp), rollback,
                            references](Table& table) mutable {
            return table.prepare_tool_result(id, std::move(message_id), payload,
                                             std::move(timestamp), rollback, references);
        });
    }
    auto prepare_hinted_tool_result(std::string id, std::string message_id, std::string payload,
                                    std::string timestamp,
                                    ::pal::native_v1::history::ToolSuccessHint hint, bool rollback,
                                    bool references) {
        return write_owner([id = std::move(id), message_id = std::move(message_id),
                            payload = std::move(payload), timestamp = std::move(timestamp),
                            hint = std::move(hint), rollback, references](Table& table) mutable {
            return table.prepare_tool_result(id, std::move(message_id), payload,
                                             std::move(timestamp), rollback, references,
                                             std::move(hint));
        });
    }
    auto prepare_typed_tool_result(std::string id, std::string message_id,
                                   ::pal::native_v1::history::ToolResultPublicationInput input,
                                   std::string timestamp, bool rollback, bool references) {
        return write_owner([id = std::move(id), message_id = std::move(message_id),
                            input = std::move(input), timestamp = std::move(timestamp), rollback,
                            references](Table& table) mutable {
            return table.prepare_typed_tool_result(id, std::move(message_id),
                                                   std::move(input.result), std::move(timestamp),
                                                   rollback, references, std::move(input.hint));
        });
    }
    auto prepare_tool_rollback(std::string const& id, std::string const& call_id,
                               ::pal::native_v1::history::ToolRollbackPin pin, bool references) {
        return write_owner([&id, &call_id, pin = std::move(pin), references](Table& table) mutable {
            return table.prepare_tool_rollback(id, call_id, std::move(pin), references);
        });
    }
    auto prepare(int kind, TurnInputs inputs) {
        return write_owner([kind, inputs = std::move(inputs)](Table& table) mutable {
            return table.prepare(static_cast<::pal::native_v1::history::TableChange>(kind),
                                 std::move(inputs));
        });
    }
    auto prepare_cold_records(TurnInputs inputs, std::string repair_root) {
        return write_owner([inputs = std::move(inputs),
                            repair_root = std::move(repair_root)](Table& table) mutable {
            return table.prepare_cold_records(std::move(inputs), std::move(repair_root));
        });
    }
    auto prepare_cold_snapshot(TurnInputs inputs, std::string repair_root,
                               std::string root_payload) {
        return write_owner([inputs = std::move(inputs), repair_root = std::move(repair_root),
                            root_payload = std::move(root_payload)](Table& table) mutable {
            return table.prepare_cold_snapshot(std::move(inputs), std::move(repair_root),
                                               std::move(root_payload));
        });
    }
    auto prepare_cold_snapshot_packed(::pal::native_v1::persistence::PackedValue input,
                                      std::string repair_root) {
        using namespace ::pal::native_v1;
        return write_owner([input = std::move(input), repair_root = std::move(repair_root)](
                               Table& table) mutable -> history::TableColdSnapshotPrepared {
            return history::prepare_packed_checkpoint(&table, std::move(input.bytes),
                                                      std::move(repair_root));
        });
    }
    auto prepare_cold_recovery_packed(::pal::native_v1::persistence::PackedValue records,
                                      std::string repair_root,
                                      ::pal::native_v1::persistence::PackedValue root) {
        using namespace ::pal::native_v1;
        return write_owner([records = std::move(records), repair_root = std::move(repair_root),
                            root = std::move(root)](
                               Table& table) mutable -> history::TableColdSnapshotPrepared {
            return history::prepare_detached_checkpoint_packed(
                &table, std::move(records.bytes), std::move(repair_root), std::move(root.bytes));
        });
    }
    auto publish(TableNumber ticket) noexcept {
        return write_owner([ticket](Table& table) { return table.publish(ticket); });
    }
    auto abort(TableNumber ticket) noexcept {
        return write_owner([ticket](Table& table) { return table.abort(ticket); });
    }
};
}
