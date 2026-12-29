#pragma once
#include "pal_native/bind_once.hpp"
#include "../include/pal_native/drain.hpp"
#include "pal_native/variant_access.hpp"
#include "pal_native/read_range.hpp"
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include <utility>
#include "result_retirement.hpp"
#include "../persistence/background_inbox.hpp"
#include "visibility.hpp"
#include "owner_stamp.hpp"
#include "pal_native/batch_series.hpp"
#include "effort.hpp"
#include "pal_native/prompt_ir.hpp"
#include "pal_native/json_values.hpp"
#include "pal_native/utf8_whitespace.hpp"
#include "round_phase.hpp"
#include "submission.hpp"
#include "archive_projection.hpp"
#include "artifact_projection.hpp"
#include "pal_native/archive_reference.hpp"
#include "pal_native/archive_calendar.hpp"
#include "frozen_text_stamp.hpp"
#include "interjection.hpp"
#include "replay_repair_loader.hpp"
#include "cold_record.hpp"
#include "summary_presentation.hpp"
#include <openssl/rand.h>
#include <array>
#include "../detail/serial_number.hpp"
#include <limits>
#include "checkpoint_msgpack.hpp"
#include <list>
#include <ranges>
#include <map>
#include <set>
#include "../include/pal_native/thread_affinity.hpp"
#include <unordered_map>
#define SM_DEF "turn_publication.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::history {
enum class TableChange : int { append = 1, replace = 2, replace_all = 3, compact_replace = 4 };
struct TableNumber {
    std::uint64_t value = 0;
};
struct TableCheckpoint {
    TableOutcome outcome;
    CheckpointCursor cursor{};
    std::vector<std::uint8_t> payload{};
    std::string references{};
};
// Immutable canonical message runs. The queue gets only byte pins. The
// series identity stays on the history owner and is never a durable cursor.
struct PackedRound {
    using Bytes = std::vector<std::uint8_t>;
    using Run = flux_foundry::lite_ptr<Bytes const>;
    Bytes header;
    std::vector<Run> runs;
    std::size_t body_size{};
    Bytes flatten() {
        header.reserve(header.size() + body_size);
        for (auto run = runs.cbegin(); run != runs.cend(); ++run)
            header.insert(header.end(), (*run)->begin(), (*run)->end());
        return std::exchange(header, {});
    }
};
struct RoundPrefix {
    MessageSeries source;
    std::vector<PackedRound::Run> runs;
    std::size_t body_size{};
};
struct RoundCapture {
    RoundPrefix prefix;
    std::optional<PackedRound> pending;
    std::size_t reused{};
};
struct TableArchiveCheckpoint {
    TableCheckpoint checkpoint;
    TableOutcome archive_outcome;
    std::string archive_rows;
    std::vector<std::string> compact_ids{};
    std::string archive_identities{};
    std::size_t index_projected{}, index_reused{};
    bool index_cache_hit{};
};
struct TableArchiveMembership {
    TableOutcome outcome{};
    std::vector<std::string> live{}, compact_ids{};
};
struct TableCutExtent {
    TableOutcome outcome;
    std::size_t total{}, boundary_messages{};
};
struct TableRestoreStamp {
    TableOutcome outcome;
    std::optional<OwnerStamp> stamp{};
};
struct TableRestoreComparison {
    TableOutcome outcome;
    std::uint64_t intra{};
    bool changed_left{};
};
struct RecordRange {
    std::ptrdiff_t start, stop;
};
struct TableIdRange {
    TableOutcome outcome;
    std::size_t total{};
    std::vector<std::string> ids{};
};
struct CompactReferences {
    TableOutcome outcome{};
    std::vector<std::string> ids{};
    struct LegacyField {
        std::size_t offset;
        std::string json;
    };
    std::vector<LegacyField> legacy{};
};
struct ConversationKeys {
    struct Row {
        std::string turn;
        std::vector<std::string> messages;
    };
    std::vector<Row> rows;
};
struct ConversationMembership {
    TableOutcome outcome;
    // In request order, one nonempty-turn flag followed by its message flags.
    std::vector<std::uint8_t> present{};
};
struct TableIdentity {
    TableOutcome outcome;
    std::uint64_t table{};
};
struct TableIndex {
    TableOutcome outcome;
    std::vector<TurnKey> keys;
};
struct TableLookup {
    TableOutcome outcome;
    TableNumber token;
};
struct TableContext {
    TableOutcome outcome;
    visibility::Facts facts{};
};
struct TableRoundSafety {
    TableOutcome outcome;
    visibility::RoundSafety evidence{};
};
struct TablePreambleBatch {
    TableOutcome outcome;
    ir::MessageBatch messages{}, wire{};
    bool plain_instruction = false;
};
// Detached next-epoch authored fixed instructions. This becomes a
// History-owned preamble only as part of compact table publication.
struct FixedPreambleCommit {
    TableOutcome validate(std::string_view incarnation, std::uint64_t generation) const;
    std::string epoch;
    ir::MessageBatch messages;
    ir::Json sources;
};
inline std::string fixed_epoch_id(std::string_view incarnation, std::uint64_t generation) {
    return ir::Json::array({incarnation, generation}).dump(-1, ' ', true);
}
inline bool detached_model_copy_needed(ir::Message const* message) noexcept {
    auto const* owner = &message->owner;
    return !message->metadata.empty() || owner->conversation.present() ||
           !owner->context.fields.empty() || owner->provider_diagnostics ||
           owner->legacy_effort_record || owner->legacy_continuity_record ||
           owner->legacy_recovery_replay ||
           !std::holds_alternative<std::monostate>(owner->committed_items) ||
           !std::holds_alternative<std::monostate>(owner->protocol_adaptation);
}
inline TableOutcome FixedPreambleCommit::validate(std::string_view incarnation,
                                                  std::uint64_t generation) const {
    auto const* value = this;
    if (generation == std::numeric_limits<std::uint64_t>::max() || !ir::valid_utf8(incarnation) ||
        value->epoch != fixed_epoch_id(incarnation, generation + 1) || !value->messages ||
        !prompt_context::valid_sources(&value->sources))
        return {TableCode::schema, "invalid next prompt epoch"};
    auto digest = prompt_context::digest(value->epoch);
    auto* hash = std::get_if<std::string>(&digest);
    if (!hash)
        return {TableCode::plan, "next prompt epoch identity unavailable"};
    bool system = false, developer = false;
    for (auto message_it = (*value->messages.get()).begin();
         message_it != (*value->messages.get()).end(); ++message_it) {
        auto* message = &*message_it;
        if ((message->role != ir::Role::system && message->role != ir::Role::developer) ||
            message->prompt_region != ir::Region::stable_system ||
            message->state != ir::State::complete ||
            message->instruction_scope != ir::Scope::persistent || message->replay ||
            message->controls.has_effort() ||
            message->controls.cache_boundary != ir::CacheBoundary::none ||
            message->controls.recovery_replay != ir::RecoveryReplay::none ||
            detached_model_copy_needed(message) || message->owner.context_projection ||
            read_range::any(message->parts.begin(), message->parts.end(), [](auto const* part) {
                return !std::holds_alternative<ir::Text>(*part);
            }))
            return {TableCode::schema, "invalid next fixed instruction"};
        auto is_system = message->role == ir::Role::system;
        if ((is_system && (system || developer)) || (!is_system && developer) ||
            message->message_id != "preamble:" + *hash + (is_system ? ":system" : ":developer"))
            return {TableCode::schema, "invalid next fixed instruction identity"};
        if (is_system)
            system = true;
        else
            developer = true;
    }
    for (auto source = value->sources.cbegin(); source != value->sources.cend(); ++source)
        if (!prompt_context::truth(&*source, "instruction") ||
            !prompt_context::truth(&*source, "prefix") ||
            prompt_context::truth(&*source, "withdrawn"))
            return {TableCode::schema, "invalid next fixed instruction evidence"};
    return {};
}
inline TableOutcome validate_fixed_preamble_commit(OwnerStamp const* source,
                                                   FixedPreambleCommit const* value) {
    return value->validate(source->incarnation, source->generation);
}

struct TablePreamble {
    TableOutcome outcome;
    TableNumber token{};
    std::string payload{};
};
struct TableBoundaryRead {
    TableOutcome outcome;
    std::optional<std::string> payload{};
};
struct TableRead {
    TableOutcome outcome;
    std::string payload{};
};
struct ConversationStampRead {
    TableOutcome outcome;
    std::optional<ir::ConversationAnnotation> payload{};
};
struct ProjectionFacts {
    [[nodiscard]] std::variant<ir::Message, TableOutcome>
    project(ir::Message const* message, ir::Region region, bool active_generation,
            HistoricalArtifactProjection artifacts);
    [[nodiscard]] std::variant<ir::Message, TableOutcome> project(ir::Message const* message,
                                                                  ir::Region region) {
        return project(message, transfer::move(region), false,
                       HistoricalArtifactProjection::refuse);
    }

    bool image = false, native_window = false, unbound_reasoning = false, effort_update = false,
         scoped_instruction = false;
    // Control capture includes otherwise-expired next-user instructions.
    bool control_exact = true, control_handoff = false, control_unbound_opaque = false;
    std::set<std::array<std::string, 3>> replay_bindings;
    void merge(ProjectionFacts const* value) {
        image |= value->image;
        native_window |= value->native_window;
        unbound_reasoning |= value->unbound_reasoning;
        effort_update |= value->effort_update;
        scoped_instruction |= value->scoped_instruction;
        control_exact &= value->control_exact;
        control_handoff |= value->control_handoff;
        control_unbound_opaque |= value->control_unbound_opaque;
        replay_bindings.insert(value->replay_bindings.begin(), value->replay_bindings.end());
    }
    void observe_replay(ir::Message const* message) {
        scoped_instruction |= message->instruction_scope == ir::Scope::next_user_message;
        if (!message->replay)
            return;
        replay_bindings.insert({message->replay->shape.value, message->replay->endpoint_id,
                                message->replay->model_id});
        native_window |= message->replay->payload.contains("_pal_compaction");
    }
};
struct TableProjectionBatch {
    TableOutcome outcome{};
    std::uint64_t table = 0;
    TableNumber token{};
    std::vector<std::string> ids{};
    ir::MessageBatch messages{};
    ProjectionFacts facts{};
};
// Optional ABI-v2 extension; the original six-field receipt remains stable.
struct TableProjectionWithFacts {
    TableProjectionBatch batch;
};
using ProjectionHead = std::variant<ir::MessageBatch, ir::ActiveInput>;
// Detached data facts issued with exactly one settled selection. They
// retain only the necessary immutable leading pins, never a mutable table
// borrow; another selection cannot invalidate them.
struct SelectedSeedFacts {
    std::uint64_t table{}, token{};
    std::string turn, source;
    std::uint64_t summary_token{};
    bool selected = false, duplicate = false;
    ir::MessageBatch head{}, empty_head{};
};
struct SelectedSeedRequest {
    bool valid = true;
    SelectedSeedFacts facts{};
    std::string source;
    SubmissionPosition cut{};
    std::optional<ProjectionHead> active{};
    bool tail_header = false;
};
struct TableSeedProjection {
    TableProjectionBatch wire{};
    ir::MessageBatch raw{};
};
struct VisibleMessages {
    MessageSeries base;
    std::size_t prefix_count;
    std::optional<ir::Message> draft;
    std::uint64_t revision;
};
struct TableRoundRead {
    TableOutcome outcome;
    std::optional<RoundWire> round;
};
struct TablePrepared {
    TableOutcome outcome;
    TableNumber ticket;
    std::vector<std::uint64_t> tokens;
};
// Passive index of the compact summary selected by the published table.
struct SummaryIdentity {
    void refresh(SummaryIdentity next) noexcept {
        turn_id.assign(std::exchange(next.turn_id, {}));
        source_id.assign(std::exchange(next.source_id, {}));
        token = next.token;
        position = next.position;
    }
    std::string turn_id, source_id;
    std::uint64_t token{};
    std::size_t position{};
};
struct TableSummaryIdentity {
    TableOutcome outcome;
    SummaryIdentity value{};
};
struct ModelContinuityState {
    TableOutcome outcome{};
    SummaryIdentity identity{};
    bool standalone = false;
    std::string anchor{};
};
struct TableColdPrepared {
    TableOutcome outcome;
    TableNumber ticket{};
    std::vector<std::uint64_t> tokens{};
    std::vector<std::string> conversation_turns{};
    std::string summary_turn{};
    std::optional<SummaryPresentation> summary{};
};
struct TableColdSnapshotPrepared {
    TableColdPrepared records;
    std::optional<OwnerStamp> stamp;
};
struct RegisteredOpening {
    RegisteredBody body;
    bool track_source;
};
struct OpeningInput {
    std::string turn_metadata;
    std::variant<std::monostate, IngressMessage, RegisteredOpening> source;
    std::optional<std::string> timestamp;
    std::variant<std::string, EffortPolicy> effort;
    std::vector<background::Item> handoffs{};
};
struct TurnInputs {
    std::vector<std::string> payloads;
};
enum class ContextAppendKind { user = 1, user_batch = 2, prompt = 3, prompt_keep_state = 4 };
struct ContextAppend {
    ContextAppendKind kind;
    TurnInputs inputs;
    std::optional<std::uint64_t> expected_revision;
    std::string coverage_namespace, metadata_payload, timestamp;
};
// Cold catalog-authored guidance, bound to the actual paired call at
// publication. It is not tool output and does not grant tool authority.
struct ToolSuccessHint {
    std::string alias, body;
    // Only the execution renderer can attest a real, nonempty metadata object.
    bool metadata_suffix = false;
};
struct ToolResultPublicationInput {
    ir::AuthoredToolResult result;
    std::optional<ToolSuccessHint> hint;
};
// Authored tool context bodies have no role, message identity, or source-call
// override. The accepted response and canonical L1 determine those facts.
struct ToolContextBody {
    std::string content, semantic_kind, metadata_payload;
    std::vector<std::string> artifacts;
    std::string background_id{}; // checkpoint sideband, never serialized into the message
};
struct ToolContexts {
    ir::ResponseRef accepted;
    std::vector<std::vector<ToolContextBody>> groups;
};

struct Turn {
    [[nodiscard]] std::variant<ir::Json, TableOutcome> encode() const;
    [[nodiscard]] TableRead render() const;
    std::string id;
    TurnState state;
    std::uint64_t revision;
    ir::Json metadata;
    MessageSeries messages;
    TurnConversationRecord conversation{};
};
// Reset retains immutable native message series and detached turn headers,
// not the live table or a packed checkpoint. Capture premeasures the exact
// portable bytes before any destructive effect. Cold read encodes the pin.
struct ResetRecoveryProof {
    std::variant<ir::Json, TableOutcome> archive() const {
        ArchiveProjection projection;
        projection.compact_ids.emplace();
        for (auto turn = turns.cbegin(); turn != turns.cend(); ++turn) {
            auto outcome =
                projection.append(&turn->id, &turn->conversation,
                                  SubmissionSpan{turn->messages, 0, turn->messages->size(), {}});
            if (!outcome)
                return outcome;
        }
        if (auto finalized = projection.finalize(); !finalized)
            return finalized;
        return transfer::move(projection).rows;
    }

    TableOutcome outcome;
    CheckpointCursor cursor{};
    std::vector<Turn> turns{};
    std::string references{};
    std::size_t packed_size{};
};
struct ResetRecoveryRead {
    ResetRecoveryProof checkpoint;
    [[nodiscard]] TableCheckpoint encode() &&;
};
struct TableResetArchiveCheckpoint {
    ResetRecoveryProof checkpoint;
    TableOutcome archive_outcome;
    std::optional<persistence::archive_outbox::PreparedBatch> batch{};
    std::string legacy_rows{};
};
// An exact detached rollback proof for one published tool-result append.
// The table token is the authority; a later publication invalidates it.
struct ToolRollbackProof {
    std::uint64_t table, successor;
    std::string call_id;
    Turn previous;
};
struct ToolRollbackPin {
    flux_foundry::lite_ptr<ToolRollbackProof const> value{};
    std::optional<ThreadAffinity> owner{};
};
// Record actions are typed value transformations, not independent
// lifecycle machines. All changed values enter the same generated
// publication/round retirement transaction.
struct DiscardAction {
    std::string message_id;
    bool if_present = false;
};
struct ReplyAction {
    std::string text, timestamp;
    bool partial = false;
};
enum class CloseKind : int { settle = 1, interrupt = 2, abort = 3 };
struct CloseAction {
    CloseKind kind;
    std::uint64_t keep_prefix = 0;
    std::string reason{}, repair_root{};
    TurnInputs contexts{};
    bool filter_committed = false, capture_rollback = false;
};
using RecordAction = std::variant<DiscardAction, ReplyAction, CloseAction>;
struct RecordRollbackProof {
    std::uint64_t table, successor;
    Turn previous;
};
struct RecordRollbackPin {
    flux_foundry::lite_ptr<RecordRollbackProof const> value{};
    std::optional<ThreadAffinity> owner{};
};
struct ToolReferenceValue {
    std::string turn_id;
    std::vector<ir::SnapshotRef> refs{};
    std::optional<ir::Json> legacy{};
};
struct ToolReferencePin {
    flux_foundry::lite_ptr<ToolReferenceValue const> value{};
};
struct TableToolPrepared {
    TableOutcome outcome{};
    TableNumber ticket{}, token{};
    ToolRollbackPin rollback{};
    ToolReferencePin references{};
    std::size_t position = 0;
};
struct ContinuityAnchorRequest {
    bool valid = true;
    std::string turn, source;
    TableNumber expected{};
    std::vector<std::string> visible;
    bool references = false;
};
struct TableContinuityAnchor {
    TableToolPrepared mutation{};
    std::string anchor{};
};
struct InitialSnapshotReferences {
    TableOutcome outcome{};
    TableNumber epoch{};
    std::vector<std::variant<ToolReferencePin, std::string>> rows{};
};
struct TableCompactPrepared {
    TableOutcome outcome{};
    TableNumber ticket{}, seed_token{};
    std::vector<ToolReferencePin> successors{};
    std::vector<std::string> retired{};
    TableNumber active_successor{};
};
struct TableContextPrepared {
    TableOutcome outcome{};
    TableNumber ticket{}, token{};
    bool changed = false;
    ToolReferencePin references{};
};
struct TableRecordPrepared {
    TableOutcome outcome{};
    TableNumber ticket{}, token{};
    bool changed = false;
    RecordRollbackPin rollback{};
    ToolReferencePin references{};
};
// A cold compatibility reader can outlive replacement of the table record.
// The pin owns one immutable Turn value (message batch already pinned),
// cached once per exact settled record. It is not a mutable table borrow.
struct TableSelectionPin {
    flux_foundry::lite_ptr<Turn const> value;
    std::optional<ThreadAffinity> owner{};
    // Issued only for settled selection; immutable checklist evidence positions
    // are computed once with that selection, never by rescanning frozen L.
    flux_foundry::lite_ptr<std::vector<std::size_t> const> checklist{};
};
struct LegacyPrefixToken {
    std::string incarnation;
    std::uint64_t generation, token;
};
struct PromptPlanInput {
    prompt_context::Request request{};
    std::variant<std::string, ir::MessageBatch> stable_payload{};
    std::optional<LegacyPrefixToken> legacy{};
    std::vector<TableSelectionPin> settled;
    TurnInputs portable_evidence{};
};
struct TablePromptPlanPrepared {
    TableOutcome outcome{};
    TableContextPrepared mutation{};
    std::string frozen{};
};
struct TableActiveRecord {
    TableOutcome outcome{};
    TableNumber token{};
    std::uint64_t revision = 0;
    struct MetadataFacts {
        bool has_effort;
        std::optional<bool> runtime_sources;
    };
    std::variant<std::string, MetadataFacts> metadata{};
    std::optional<ir::Role> last_role{};
    std::vector<std::string> raw_ids{}, excludable{};
    std::vector<std::size_t> result_positions{};
    TableContext context{};
    TableSelectionPin raw{};
};
struct TableActiveProjection {
    TableProjectionBatch batch{};
    TableSelectionPin raw{};
    ir::ActiveInput active{};
};
struct TableSelectedRecord {
    std::string id;
    TableProjectionBatch projection;
    TableContext context;
    TableSelectionPin raw;
};
struct TablePosition {
    TableOutcome outcome{};
    SubmissionPosition position{};
};
struct TableSubmissionCandidates {
    TableOutcome outcome{};
    TableNumber epoch{};
    std::vector<std::string> ids{};
};
struct TableSubmission {
    TableOutcome outcome{};
    SubmissionPin pin{};
};
struct TableFrozenSpan {
    TableOutcome outcome{};
    FrozenSpanPin pin{};
};
struct TableDiagnosticRight {
    TableOutcome outcome{};
    DiagnosticRightPin pin{};
};
struct BorrowedTurnTokens {
    std::set<std::uint64_t> values;
};
struct TableFrozenSource {
    TableOutcome outcome{};
    FrozenSpanPin pin{};
    bool summary_only = true;
};
// Pending spellings have no authority to validate or install. The frozen
// body is shared unchanged with the completed receipt.
struct FrozenStampDraft {
    flux_foundry::lite_ptr<FrozenSpanProof const> body;
    std::optional<ThreadAffinity> owner{};
    bool summary_only;
    std::string suffix, lines;
    std::vector<std::size_t> offsets;
};
struct FrozenDraftPin {
    flux_foundry::lite_ptr<FrozenStampDraft const> value;
};
struct BorrowedFrozenTurn {
    std::size_t position;
    std::string id;
    std::uint64_t token;
    std::size_t count;
};
using FrozenSpelling = std::variant<std::string, BorrowedFrozenTurn>;
struct TableMixedSource {
    TableFrozenSource source{};
    FrozenDraftPin draft{};
    std::vector<FrozenSpelling> spellings{};
    ProjectionFacts facts{};
};
struct MessageDigests {
    std::vector<std::string> values;
};
inline TableFrozenSource seal_frozen_stamp(flux_foundry::lite_ptr<FrozenSpanProof const> body,
                                           ThreadAffinity owner, bool summary,
                                           std::string_view suffix, std::string_view lines) {
    auto hashed = prompt_context::digest(lines);
    if (std::holds_alternative<prompt_context::Failure>(hashed))
        return {{TableCode::plan,
                 std::get<prompt_context::Failure>(transfer::move(hashed)).diagnostic}};
    return {
        {},
        {transfer::move(body), owner, std::get<std::string>(transfer::move(hashed)).append(suffix)},
        summary};
}
inline TableFrozenSource complete_frozen_source(FrozenDraftPin pin, MessageDigests digests) {
    if (!pin.value)
        return {{TableCode::invalid, "missing compact stamp draft"}};
    auto const* draft = &*pin.value;
    if (!draft->owner || !draft->owner->here())
        return {{TableCode::wrong_owner, "foreign compact stamp draft"}};
    if (digests.values.size() != draft->offsets.size())
        return {{TableCode::invalid, "compact message digest count mismatch"}};
    auto lines = draft->lines;
    for (std::size_t i = 0; i < digests.values.size(); ++i) {
        auto const* digest = &digests.values[i];
        if (digest->size() != 64 ||
            digest->find_first_not_of("0123456789abcdef") != std::string::npos)
            return {{TableCode::invalid, "invalid compact message digest"}};
        lines.replace(draft->offsets[i], digest->size(), *digest);
    }
    return seal_frozen_stamp(draft->body, *draft->owner, draft->summary_only, draft->suffix, lines);
}
struct TableSelection {
    TableOutcome outcome{};
    TableNumber token{};
    bool unchanged = false;
    std::vector<TableSelectedRecord> records{};
    ir::BatchSeries series{};
    ProjectionFacts summary{};
    std::size_t message_count = 0;
};
// Exact model-facing pins from the History owner. No raw owner metadata
// or materialized history crosses this boundary. A subsequent active
// publication does not invalidate the settled series.
struct TableModelProjection {
    TableOutcome outcome{};
    std::uint64_t table{};
    TableNumber selection{}, active{};
    bool reused_settled = false;
    ir::StableBatchList stable{};
    ir::ActiveInput right{};
};
struct TableIdleProjection {
    TableOutcome outcome;
    TableNumber selection{};
    ir::BatchSeries series{};
    bool handoff = false, incompatible = false;
};
struct TableControlSelection {
    TableOutcome outcome{};
    bool handoff = false, unbound_opaque = false;
};
struct TableControlAdjustment {
    std::size_t batch_index{}, absolute_offset{};
    bool inserted = false;
    TableProjectionBatch batch;
    ir::MessageBatch raw; // a single detached adjusted message for the explicit cold reader
    ir::BatchSeries series;
    ProjectionFacts facts;
    std::size_t message_count{};
};
struct TableControlProjection {
    TableOutcome outcome{};
    bool handoff = false, unbound_opaque = false;
    std::optional<TableSeedProjection> seed{};
    std::optional<TableControlAdjustment> adjustment{};
};
struct TurnTxn final : jacquard::TurnPublication::Machine<TurnTxn> {

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(TurnTxn::validate_rulebook());

[[nodiscard]] inline TableOutcome table_error(ir::Error e) noexcept {
    switch (e.kind) {
    case ir::ErrorKind::syntax:
        return {TableCode::syntax, e.diagnostic};
    case ir::ErrorKind::limit:
        return {TableCode::limit, e.diagnostic};
    case ir::ErrorKind::schema:
        return {TableCode::schema, e.diagnostic};
    }
    return {TableCode::invalid, "unknown IR error"};
}
struct DecodedTurn {
    Turn value;
    submission_detail::ProtocolIndex protocol;
};
using TurnResult = std::variant<DecodedTurn, TableOutcome>;
[[nodiscard]] inline TurnResult validate_turn(Turn turn) {
    if (!turn.conversation.import(&turn.metadata))
        return TableOutcome{TableCode::schema, "invalid or duplicate turn conversation record"};
    auto const* batch = &turn.messages;
    if (!*batch)
        return TableOutcome{TableCode::schema, "missing history message series"};
    std::set<std::string_view> calls, results;
    submission_detail::ProtocolIndex protocol;
    protocol.complete_extent = (*batch)->size();
    protocol.closed.resize((*batch)->size() + 1);
    protocol.closed[0] = 1;
    std::size_t position = 0, unmatched = 0;
    for (auto message : **batch) {
        if (turn.state != TurnState::active && message->state == ir::State::in_progress)
            return TableOutcome{TableCode::schema, "closed turn has in-progress message"};
        if (message->state != ir::State::complete && protocol.complete_extent == (*batch)->size())
            protocol.complete_extent = position;
        for (auto part_it = (message->parts).begin(); part_it != (message->parts).end();
             ++part_it) {
            auto* part = &*part_it;
            if (auto* call = std::get_if<ir::ToolCall>(part)) {
                if (!calls.insert(call->call_id).second)
                    return TableOutcome{TableCode::schema, "duplicate tool call"};
                if (results.contains(call->call_id))
                    --unmatched;
                else
                    ++unmatched;
            } else if (auto* result = std::get_if<ir::ToolResult>(part)) {
                if (!results.insert(result->call_id).second)
                    return TableOutcome{TableCode::schema, "duplicate tool result"};
                if (calls.contains(result->call_id))
                    --unmatched;
                else
                    ++unmatched;
            }
        }
        protocol.closed[++position] = unmatched == 0;
    }
    for (auto id : results)
        if (!calls.contains(id))
            return TableOutcome{TableCode::schema, "orphan tool result"};
    if (turn.state != TurnState::active && calls.size() != results.size())
        return TableOutcome{TableCode::schema, "closed turn has pending calls"};
    return DecodedTurn{transfer::move(turn), transfer::move(protocol)};
}
[[nodiscard]] inline TurnResult decode_turn_fields(ir::Json v) {
    if (!v.is_object() || v.size() != 5 || !v.contains("turn_id") || !v.contains("state") ||
        !v.contains("revision") || !v.contains("metadata") || !v.contains("messages"))
        return TableOutcome{TableCode::schema, "invalid turn fields"};
    if (!v["turn_id"].is_string() || !v["state"].is_string() ||
        !v["revision"].is_number_unsigned() || !v["metadata"].is_object())
        return TableOutcome{TableCode::schema, "invalid turn header"};
    auto id = std::exchange(v["turn_id"].get_ref<std::string&>(), {});
    if (id.find_first_not_of(" \t\r\n\v\f") == id.npos || id.find('\0') != id.npos)
        return TableOutcome{TableCode::schema, "invalid turn identity"};
    auto const* state = &v["state"].get_ref<std::string const&>();
    TurnState phase;
    if (*state == "active")
        phase = TurnState::active;
    else if (*state == "settled")
        phase = TurnState::settled;
    else if (*state == "interrupted")
        phase = TurnState::interrupted;
    else if (*state == "aborted")
        phase = TurnState::aborted;
    else
        return TableOutcome{TableCode::schema, "unknown turn state"};
    auto messages = ir::decode_messages(std::exchange(v["messages"], {}));
    if (std::holds_alternative<ir::Error>(messages))
        return table_error(std::get<ir::Error>(transfer::move(messages)));
    auto batch = std::get<ir::MessageBatch>(transfer::move(messages));
    return validate_turn({transfer::move(id), phase, v["revision"].get<std::uint64_t>(),
                          std::exchange(v["metadata"], {}), MessageSeries(transfer::move(batch))});
}
[[nodiscard]] inline TurnResult decode_turn(std::string_view payload) {
    auto parsed = ir::parse_json(payload);
    if (std::holds_alternative<ir::Error>(parsed))
        return table_error(std::get<ir::Error>(transfer::move(parsed)));
    return decode_turn_fields(std::get<ir::Json>(transfer::move(parsed)));
}
using EncodedTurn = std::variant<ir::Json, TableOutcome>;
[[nodiscard]] inline ir::Json encode_turn_fields(std::string const* id, TurnState phase,
                                                 ir::Json metadata, std::uint64_t revision,
                                                 ir::Json messages) {
    auto state = [phase]() -> std::string_view {
        switch (phase) {
        case TurnState::active:
            return "active";
        case TurnState::settled:
            return "settled";
        case TurnState::interrupted:
            return "interrupted";
        case TurnState::aborted:
            return "aborted";
        }
        return {};
    }();
    ir::Json value = {{"turn_id", *id},
                      {"state", state},
                      {"revision", revision},
                      {"metadata", transfer::move(metadata)},
                      {"messages", transfer::move(messages)}};
    return value;
}
inline TableRead read_diagnostic_right(DiagnosticRightPin pin) {
    if (!pin.value)
        return {{TableCode::invalid, "diagnostic R snapshot missing"}, {}};
    auto messages = ir::Json::array();
    messages.get_ref<ir::Json::array_t&>().reserve(pin.value->count);
    for (auto span = pin.value->spans.cbegin(); span != pin.value->spans.cend(); ++span)
        for (std::size_t i = 0; i < span->size(); ++i) {
            auto value = ir::encode_message(span->at(i));
            if (std::holds_alternative<ir::Error>(value))
                return {table_error(std::get<ir::Error>(transfer::move(value))), {}};
            messages.push_back(std::get<ir::Json>(transfer::move(value)));
        }
    return {{}, messages.dump()};
}
inline TableRead read_frozen_turn(FrozenSpanPin pin, TableNumber position) {
    // Detached source reads use only immutable pin-owned data. Table operations still check the owner.
    if (!pin.value || position.value >= pin.value->turns.size())
        return {{TableCode::invalid, "compact source record out of range"}, {}};
    auto const* turn = &pin.value->turns[position.value];
    if (!turn->header)
        return {{TableCode::invalid, "compact source header unavailable"}, {}};
    auto messages = ir::Json::array();
    messages.get_ref<ir::Json::array_t&>().reserve(turn->messages.size());
    for (std::size_t n = 0; n < turn->messages.size(); ++n) {
        auto encoded = ir::encode_message(turn->messages.at(n));
        if (std::holds_alternative<ir::Error>(encoded))
            return {table_error(std::get<ir::Error>(transfer::move(encoded))), {}};
        messages.push_back(std::get<ir::Json>(transfer::move(encoded)));
    }
    return {{},
            encode_turn_fields(&turn->turn_id, turn->header->state,
                               turn->header->conversation.export_fields(turn->header->metadata),
                               turn->header->revision, transfer::move(messages))
                .dump()};
}
inline TableIdRange read_frozen_ids(FrozenSpanPin pin) {
    if (!pin.value)
        return {{TableCode::invalid, "compact source missing"}};
    TableIdRange result{};
    for (auto turn = pin.value->turns.cbegin(); turn != pin.value->turns.cend(); ++turn) {
        for (std::size_t n = 0; n < turn->messages.size(); ++n)
            result.ids.push_back(turn->messages.at(n)->message_id);
    }
    result.total = result.ids.size();
    return result;
}
[[nodiscard]] inline ir::Json encode_turn_fields(Turn const* turn, std::uint64_t revision,
                                                 ir::Json messages) {
    return encode_turn_fields(&turn->id, turn->state,
                              turn->conversation.export_fields(turn->metadata), revision,
                              transfer::move(messages));
}
[[nodiscard]] inline EncodedTurn Turn::encode() const {
    auto const* turn = this;
    auto messages = ir::Json::array();
    messages.get_ref<ir::Json::array_t&>().reserve(turn->messages->size());
    for (auto message : *turn->messages) {
        auto encoded = ir::encode_message(message);
        if (std::holds_alternative<ir::Error>(encoded))
            return table_error(std::get<ir::Error>(transfer::move(encoded)));
        messages.push_back(std::get<ir::Json>(transfer::move(encoded)));
    }
    return encode_turn_fields(turn, turn->revision, transfer::move(messages));
}
[[nodiscard]] inline TableRead Turn::render() const {
    auto value = encode();
    if (std::holds_alternative<TableOutcome>(value))
        return {std::get<TableOutcome>(transfer::move(value)), {}};
    return {{}, std::get<ir::Json>(value).dump()};
}
[[nodiscard]] inline TableRead encode_turn(Turn const* turn) {
    return turn->render();
}
inline ir::Json checkpoint_keys(std::vector<TurnKey> const* keys) {
    auto result = ir::Json::array();
    for (auto key = (*keys).cbegin(); key != (*keys).cend(); ++key)
        result.push_back(ir::Json::array({key->id, key->token}));
    return result;
}
inline constexpr std::size_t max_checkpoint_capture_bytes = 256ull * 1024 * 1024;
inline ir::Json checkpoint_payload(CheckpointCursor const* current, CheckpointCursor const* prior,
                                   ir::Json changed) {
    return {{"table", current->table},
            {"prior_table", prior->table == current->table ? current->table : 0},
            {"prior",
             prior->table == current->table ? checkpoint_keys(&prior->keys) : ir::Json::array()},
            {"keys", checkpoint_keys(&current->keys)},
            {"changed", transfer::move(changed)}};
}
inline TableCheckpoint ResetRecoveryRead::encode() && {
    auto* proof = &checkpoint;
    if (!proof->outcome)
        return {proof->outcome};
    auto count = proof->turns.size();
    if (!proof->packed_size || proof->packed_size > max_checkpoint_capture_bytes ||
        count != proof->cursor.keys.size() || count > std::numeric_limits<std::uint32_t>::max())
        return {{TableCode::invalid, "invalid reset recovery extent"}};
    CheckpointBufferSink packed(proof->packed_size, proof->packed_size);
    CheckpointCursor empty{};
    if (!packed.begin(&proof->cursor, &empty, count))
        return {{TableCode::invalid, "reset recovery envelope changed"}};
    for (auto turn = proof->turns.cbegin(); turn != proof->turns.cend(); ++turn) {
        auto encoded = turn->encode();
        if (std::holds_alternative<TableOutcome>(encoded))
            return {std::get<TableOutcome>(transfer::move(encoded))};
        if (!packed.append(&(std::get<ir::Json>(encoded))))
            return {{TableCode::invalid, "reset recovery encoding extent changed"}};
    }
    if (packed.size() != proof->packed_size)
        return {{TableCode::invalid, "reset recovery encoding extent changed"}};
    return {{},
            std::exchange(proof->cursor, {}),
            packed.finish(),
            std::exchange(proof->references, {})};
}
inline TableCheckpoint read_reset_recovery(ResetRecoveryRead value) {
    return transfer::move(value).encode();
}
// Only explicit IR references acquire durable snapshot ownership.
[[nodiscard]] inline std::variant<ir::Json, TableOutcome>
checkpoint_references(ir::Json const* turn) {
    auto refs = ir::Json::array();
    for (auto message_it = ((*turn)["messages"]).begin(); message_it != ((*turn)["messages"]).end();
         ++message_it) {
        auto* message = &*message_it;
        for (auto item = (*message)["parts"].begin(); item != (*message)["parts"].end(); ++item)
            if (auto found = item->find("snapshot_refs"); found != item->end())
                for (auto ref = (*found).cbegin(); ref != (*found).cend(); ++ref)
                    refs.push_back(*ref);
        auto const* metadata = &(*message)["metadata"];
        auto items = metadata->find("result_snapshots");
        if (items != metadata->end()) {
            if (!items->is_array())
                return TableOutcome{TableCode::schema, "invalid result snapshot metadata"};
            for (auto ref = (*items).cbegin(); ref != (*items).cend(); ++ref)
                refs.push_back(*ref);
        }
    }
    return refs;
}

[[nodiscard]] inline ir::Json snapshot_payload(ir::SnapshotRef const* ref) {
    return {{"snapshot_id", ref->snapshot_id},
            {"path", ref->path},
            {"digest", ref->digest},
            {"size_bytes", ref->size_bytes},
            {"origin_call_id", ref->origin_call_id},
            {"coverage", ref->coverage}};
}
// Match the transcript projection: top-level refs first, then the first typed
// tool result (which replaces any legacy result state on that message).
inline TableRead read_frozen_compact_refs(FrozenSpanPin pin, bool scope_safe) {
    if (!pin.value)
        return {{TableCode::invalid, "compact source missing"}, {}};
    if (!pin.value->compact_reference_messages)
        return {{TableCode::unsupported, "compact reference index unavailable"}, {}};
    auto refs = ir::Json::array();
    auto append = [refs = &refs](ir::Json const* metadata, char const* key) {
        auto found = metadata->find(key);
        if (found == metadata->end())
            return true;
        if (!found->is_array())
            return false;
        for (auto ref = (*found).cbegin(); ref != (*found).cend(); ++ref)
            refs->push_back(*ref);
        return true;
    };
    for (auto position : *pin.value->compact_reference_messages) {
        auto const* message = pin.value->turns[position.turn].messages.at(position.message);
        if (scope_safe && message->role == ir::Role::developer &&
            message->semantic_kind == "pal_prompt_context") {
            if (message->owner.context.truthy(ir::ContextField::authored))
                continue;
        }
        if (!append(&message->metadata, "result_snapshots"))
            return {{TableCode::unsupported, "legacy compact result references"}, {}};
        auto result =
            read_range::first(message->parts.begin(), message->parts.end(), [](auto const* part) {
                return std::holds_alternative<ir::ToolResult>(*part);
            });
        if (result != message->parts.end()) {
            for (auto ref = std::get<ir::ToolResult>(*result).snapshot_refs.cbegin();
                 ref != std::get<ir::ToolResult>(*result).snapshot_refs.cend(); ++ref)
                refs.push_back(snapshot_payload(&*ref));
        } else if (auto state = message->metadata.find("_pal_result_state");
                   state != message->metadata.end() && !state->is_null()) {
            if (!state->is_object() || !append(&*state, "snapshot_refs"))
                return {{TableCode::unsupported, "legacy compact result state"}, {}};
        }
    }
    return {{}, refs.dump()};
}
template <class Messages>
[[nodiscard]] inline std::variant<ir::Json, TableOutcome>
legacy_tool_reference_facts(Messages messages) {
    auto refs = ir::Json::array();
    for (auto message : messages) {
        for (auto part = (message->parts).begin(); part != (message->parts).end(); ++part)
            if (auto* result = std::get_if<ir::ToolResult>(&*part))
                for (auto ref = result->snapshot_refs.cbegin(); ref != result->snapshot_refs.cend();
                     ++ref)
                    refs.push_back(snapshot_payload(&*ref));
        auto items = message->metadata.find("result_snapshots");
        if (items != message->metadata.end()) {
            if (!items->is_array())
                return TableOutcome{TableCode::schema, "invalid result snapshot metadata"};
            for (auto ref = items->cbegin(); ref != items->cend(); ++ref)
                refs.push_back(*ref);
        }
    }
    return refs;
}
template <class Messages>
[[nodiscard]] inline std::variant<ToolReferencePin, TableOutcome>
tool_reference_facts(std::string_view id, Messages messages) {
    ToolReferenceValue value{std::string(id)};
    std::map<std::string, std::size_t, std::less<>> positions;
    auto add = [positions = &positions, value = &value](ir::SnapshotRef ref) {
        auto [found, inserted] = positions->try_emplace(ref.snapshot_id, value->refs.size());
        if (inserted)
            value->refs.push_back(transfer::move(ref));
        else {
            auto* prior = &value->refs[found->second];
            prior->path.assign(std::exchange(ref.path, {}));
            prior->digest.assign(std::exchange(ref.digest, {}));
            prior->size_bytes = ref.size_bytes;
            prior->origin_call_id.assign(std::exchange(ref.origin_call_id, {}));
            prior->coverage.assign(std::exchange(ref.coverage, {}));
        }
    };
    for (auto message : messages) {
        for (auto part = (message->parts).begin(); part != (message->parts).end(); ++part)
            if (auto* result = std::get_if<ir::ToolResult>(&*part))
                for (auto ref = result->snapshot_refs.cbegin(); ref != result->snapshot_refs.cend();
                     ++ref)
                    add(*ref);
        auto items = message->metadata.find("result_snapshots");
        if (items == message->metadata.end())
            continue;
        if (!items->is_array())
            return TableOutcome{TableCode::schema, "invalid result snapshot metadata"};
        for (auto ref_it = (*items).begin(); ref_it != (*items).end(); ++ref_it) {
            auto* ref = &*ref_it;
            auto decoded = ir::decode_snapshot_reference(*ref);
            if (std::holds_alternative<ir::Error>(decoded)) {
                // Old authored metadata allowed coercions ignored by the strict
                // typed reference schema. Only its explicit cold reader may normalize.
                auto legacy = legacy_tool_reference_facts(messages);
                if (std::holds_alternative<TableOutcome>(legacy))
                    return std::get<TableOutcome>(transfer::move(legacy));
                return ToolReferencePin{
                    flux_foundry::make_lite_ptr<ToolReferenceValue const>(ToolReferenceValue{
                        std::string(id), {}, std::get<ir::Json>(transfer::move(legacy))})};
            }
            add(std::get<ir::SnapshotRef>(transfer::move(decoded)));
        }
    }
    return ToolReferencePin{
        flux_foundry::make_lite_ptr<ToolReferenceValue const>(transfer::move(value))};
}
[[nodiscard]] inline std::variant<ToolReferencePin, TableOutcome>
tool_reference_facts(Turn const* turn) {
    return tool_reference_facts(turn->id, *turn->messages);
}
[[nodiscard]] inline TableRead read_tool_reference_facts(ToolReferencePin pin) {
    if (!pin.value)
        return {{TableCode::schema, "missing tool reference pin"}, {}};
    if (pin.value->legacy)
        return {{}, pin.value->legacy->dump()};
    auto refs = ir::Json::array();
    for (auto ref = pin.value->refs.cbegin(); ref != pin.value->refs.cend(); ++ref)
        refs.push_back(snapshot_payload(&*ref));
    return {{}, refs.dump()};
}

// The list owns record values; the index contains only owner-local iterators.
// Each prepared candidate owns its detached list/map nodes. Publishing does
// not allocate or invoke callbacks. A reentrant writer advances the epoch,
// making all older candidates stale without rejecting the legitimate writer.
enum class ProjectionScope : std::uint8_t { ordinary, preserve };
class TurnTable final {
    static constexpr std::size_t projection_index(ProjectionScope scope) noexcept {
        return scope == ProjectionScope::preserve ? 1 : 0;
    }
    struct ActiveRun {
        ir::MessageBatch::Identity source;
        std::size_t position, first, count;
        bool first_input;
        std::optional<std::size_t> dynamic_offset;
        ir::MessageBatch projected;
        ProjectionFacts facts;
        auto range() const {
            return ir::MessageSlice::select(projected, 0, count);
        }
        bool matches(ir::MessageBatch batch, std::size_t offset, std::size_t extent, bool first,
                     std::optional<std::size_t> dynamic) const noexcept {
            return source.matches(transfer::move(batch)) && this->first == offset &&
                   count == extent && first_input == first && dynamic_offset == dynamic;
        }
    };
    using ActiveRuns = std::vector<ActiveRun>;
    struct ProjectionCache {
        std::uint64_t token = 0;
        ir::MessageBatch projection{};
        std::vector<std::string> ids{};
        ProjectionFacts facts{};
        ir::ActiveInput active{};
        flux_foundry::lite_ptr<ActiveRuns const> runs{};
        std::string dynamic_id{};
    };
    struct Record {
        std::uint64_t token;
        Turn turn;
        RoundMachine phase;
        std::optional<RoundDraft> draft;
        std::uint64_t refs_token = 0;
        ir::Json references{};
        std::array<std::optional<ProjectionCache>, 2> projections{ProjectionCache{},
                                                                  ProjectionCache{}};
        std::set<std::string, std::less<>> successful_tools{};
        std::string preamble_epoch{};
        std::optional<visibility::Facts> settled_view{};
        std::optional<visibility::Facts> active_view{};
        std::uint64_t active_view_token = 0;
        std::optional<prompt_context::ActiveIndex> prompt_index{};
        std::optional<TableSelectionPin> selected_raw{};
        std::uint64_t selected_token = 0;
        submission_detail::ProtocolIndex protocol{};
        bool has_effort_window = false, has_effort_update = false;
        struct PartPosition {
            std::size_t message, part;
        };
        std::vector<PartPosition> settled_references{};
        bool has_retained_results = false, has_snapshot_references = false;
        std::unique_ptr<TableSeedProjection> seed_projection{};
        bool legacy_candidate = false, legacy_canonical = false;
        // Derived passive facts only, valid for this exact record revision.
        std::unique_ptr<ArchiveRecordIndex> archive_index{};
    };
    static_assert(std::is_nothrow_move_assignable_v<ir::Message>);
    static_assert(std::is_nothrow_move_assignable_v<Turn>);
    static_assert(std::is_nothrow_move_assignable_v<RoundDraft>);
    static_assert(std::is_nothrow_destructible_v<Record>);
    struct PreambleValue {
        ir::Json stable, sources;
        ir::MessageBatch messages, wire;
        bool plain_instruction;
    };
    struct Preamble {
        flux_foundry::lite_ptr<PreambleValue const> value;
        std::size_t count;
        std::uint64_t token;
    };
    [[nodiscard]] static SummaryIdentity summary_in(Record const* record) {
        SummaryIdentity result{record->turn.id, {}, record->token};
        for (std::size_t i = 0; i < record->turn.messages->size(); ++i) {
            auto const* message = (*record->turn.messages)[i];
            if (message->semantic_kind != "runtime_context_summary")
                continue;
            if (summary_rendered_text(message).empty() &&
                !(message->replay && message->replay->payload.contains("_pal_compaction")))
                continue;
            result.source_id.assign(message->message_id);
            result.position = i;
            break;
        }
        return result;
    }
    struct AliasHash {
        using is_transparent = void;
        std::size_t operator()(std::string_view alias) const noexcept {
            return std::hash<std::string_view>{}(alias);
        }
    };
    struct Data {
        [[nodiscard]] TableOutcome prepare_last_preamble(Data const* live) {
            auto* record = &records.back();
            auto state = record->turn.metadata.find("prompt_context_state");
            if (state == record->turn.metadata.end())
                return {};
            record->legacy_candidate = !state->is_object() || state->contains("date_pin");
            if (record->legacy_candidate) {
                ++legacy_candidates;
                record->legacy_canonical =
                    canonical_legacy_instructions((prompt_context::field(&*state, "stable")));
            }
            if (!state->is_object())
                return {};
            auto epoch = state->find("preamble_epoch");
            if (epoch == state->end())
                return {};
            auto stable = state->find("stable");
            if (!epoch->is_string() || epoch->get_ptr<const std::string*>()->empty() ||
                stable == state->end() || !stable->is_array())
                return {TableCode::schema, "invalid frozen prompt epoch"};
            record->preamble_epoch.assign(epoch->get_ref<std::string const&>());
            auto baseline = state->find("preamble_sources");
            static const auto empty_sources = ir::Json::object();
            auto const* sources = &(baseline == state->end() ? empty_sources : *baseline);
            if (!sources->is_object())
                return {TableCode::schema, "invalid frozen prompt source baseline"};
            for (auto source = (*sources).cbegin(); source != (*sources).cend(); ++source) {
                if (!source->is_object() || !source->contains("digest") ||
                    !source->at("digest").is_string() || !source->contains("instruction") ||
                    source->at("instruction") != true || !source->contains("prefix") ||
                    source->at("prefix") != true)
                    return {TableCode::schema, "invalid frozen instruction evidence"};
            }

            auto old = live->preambles.find(record->preamble_epoch);
            if (old != live->preambles.end() &&
                (!equivalent_json(&old->second.value->stable, &*stable) ||
                 !equivalent_json(&old->second.value->sources, sources)))
                return {TableCode::invalid, "frozen prompt changed within its epoch"};
            auto local = preambles.find(record->preamble_epoch);
            if (local != preambles.end()) {
                if (!equivalent_json(&local->second.value->stable, &*stable) ||
                    !equivalent_json(&local->second.value->sources, sources))
                    return {TableCode::invalid, "conflicting frozen prompt epoch"};
                ++local->second.count;
            } else {
                // Validate the advertised values using the native IR schema on first
                // admission. A warm immutable pin does not decode the stable messages.
                if (old != live->preambles.end()) {
                    preambles.emplace(record->preamble_epoch,
                                      Preamble{old->second.value, 1, old->second.token});
                } else {
                    auto decoded = ir::decode_messages(*stable);
                    if (std::holds_alternative<ir::Error>(decoded))
                        return table_error(std::get<ir::Error>(transfer::move(decoded)));
                    auto messages = std::get<ir::MessageBatch>(transfer::move(decoded));
                    for (auto m = messages->begin(); m != messages->end(); ++m)
                        if (m->role != ir::Role::system && m->role != ir::Role::developer)
                            return {TableCode::schema, "non-instruction in frozen prompt"};
                    std::optional<ir::MessageBatch> wire(messages);
                    if (read_range::any(messages->begin(), messages->end(),
                                        [](auto const* message) {
                                            return message->controls.has_effort() ||
                                                   detached_model_copy_needed(message);
                                        })) {
                        std::vector<ir::Message> projected;
                        projected.reserve(messages->size());
                        ProjectionFacts facts;
                        for (auto message_it = (*messages.get()).begin();
                             message_it != (*messages.get()).end(); ++message_it) {
                            auto* message = &*message_it;
                            auto result = facts.project(message, message->prompt_region);
                            if (std::holds_alternative<TableOutcome>(result)) {
                                auto failure = std::get<TableOutcome>(transfer::move(result));
                                if (failure.code != TableCode::unsupported)
                                    return failure;
                                wire.reset();
                                break;
                            }
                            projected.emplace_back(std::get<ir::Message>(transfer::move(result)));
                        }
                        if (wire) {
                            auto sealed =
                                ir::NativeValues::seal_messages(transfer::move(projected));
                            if (std::holds_alternative<ir::Error>(sealed))
                                return table_error(std::get<ir::Error>(transfer::move(sealed)));
                            wire.emplace(std::get<ir::MessageBatch>(transfer::move(sealed)));
                        }
                    }
                    bool plain =
                        wire &&
                        read_range::all(messages->begin(), messages->end(), [](auto const* m) {
                            return m->prompt_region == ir::Region::stable_system &&
                                   m->state == ir::State::complete &&
                                   m->instruction_scope == ir::Scope::persistent && !m->replay &&
                                   !m->controls.has_effort() &&
                                   read_range::all(
                                       m->parts.begin(), m->parts.end(), [](auto const* part) {
                                           return std::holds_alternative<ir::Text>(*part);
                                       });
                        });
                    auto value = flux_foundry::make_lite_ptr<const PreambleValue>(
                        PreambleValue{*stable, *sources, transfer::move(messages),
                                      transfer::move(wire).value_or(ir::MessageBatch{}), plain});
                    preambles.emplace(record->preamble_epoch,
                                      Preamble{transfer::move(value), 1, record->token});
                }
            }
            return {};
        }
        std::list<Record> records;
        std::map<std::string, std::list<Record>::iterator, std::less<>> index;
        std::unordered_map<std::string, std::size_t, AliasHash, std::equal_to<>> successes;
        std::map<std::string, Preamble, std::less<>> preambles;
        std::size_t legacy_candidates = 0;
        SummaryIdentity summary;
    };
    struct Candidate {
        TableChange kind;
        std::uint64_t epoch;
        Data data;
        TurnTxn txn;
        // Compact replacement addresses retained R nodes by identity, never a
        // borrowed iterator across the reservation boundary.
        std::vector<std::string> compact_order{};
        std::set<std::string, std::less<>> compact_retained{};
    };
    inline static pal::native_v1::detail::SerialIssuer const next_table_;
    static std::uint64_t allocate_table() noexcept {
        return next_table_.next().value_or(0);
    }
    const std::uint64_t table_id_ = allocate_table();
    const ThreadAffinity owner_{};
    static_assert(std::is_nothrow_move_constructible_v<Data>);
    std::optional<Data> current_{Data{}};
    // First observed assistant timestamps are owner-only, not part of the
    // semantic request or the history revision. Compact retires dead keys.
    struct ConversationStamp {
        ir::ConversationAnnotation value;
        bool present = false;
    };
    using ConversationStamps = std::map<std::string, ConversationStamp, std::less<>>;
    std::map<std::string, ConversationStamps, std::less<>> conversation_stamps_;
    // One exact ordered inventory; never owns history or a projection pin.
    struct MergedArchiveIndex {
        std::vector<TurnKey> keys;
        std::string encoded;
        std::vector<std::string> compact_ids;
    };
    std::optional<MergedArchiveIndex> merged_archive_index_;
    static constexpr std::size_t max_merged_archive_cache_bytes = 4ull * 1024 * 1024;
    std::map<std::uint64_t, Candidate> pending_;
    const HistoricalArtifactProjection artifact_projection_;
    std::uint64_t epoch_ = 0, next_ticket_ = 1, next_token_ = 1;
    // Derived closed-record revision, independent of active R mutations.
    std::uint64_t settled_epoch_ = 0, next_selection_ = 1;
    struct SelectionCache {
        std::uint64_t epoch = 0, token = 0;
        std::string input;
        std::size_t record_count = 0;
        bool control_exact = false, control_handoff = false, control_unbound = false,
             seed_duplicate = false;
        ir::BatchSeries series;
        std::vector<TableSelectionPin> checklist_evidence;
        ir::MessageBatch seed_head{};
        std::optional<std::pair<std::size_t, std::size_t>> first_model_history{};
        struct Placement {
            ir::MessageBatch seed;
            ir::BatchSeries series;
            std::string anchor;
        };
        std::optional<Placement> placed{};
        std::string model_anchor;
        std::optional<std::pair<std::size_t, std::size_t>> model_anchor_location{};
        bool model_anchor_ambiguous = false;
        SummaryIdentity seed_identity{};
        bool seed_selected = false;
        ProjectionFacts control_facts;
        std::vector<TurnKey> control_keys;
        std::size_t control_count{};
        std::optional<SubmissionPosition> control_cut{};
        std::optional<TableControlProjection> control_adjustment{};
    };
    std::array<std::optional<SelectionCache>, 2> selections_{SelectionCache{}, SelectionCache{}};
    struct SettledChecklistCache {
        std::string active_id;
        // Each selection seals a fresh checklist index with its record. Its
        // identity suffices for the cache and never keeps a retired turn alive.
        std::vector<flux_foundry::lite_ptr<std::vector<std::size_t> const>> records;
        prompt_context::ChecklistView view;
    };
    std::optional<SettledChecklistCache> settled_checklist_;
    bool on_owner() const noexcept {
        return owner_.here();
    }
    using SeriesResult = std::variant<MessageSeries, TableOutcome>;
    template <class F> static void visit_visible(Record const* record, F visit) {
        auto const* messages = record->turn.messages.view();
        auto size = record->draft ? record->draft->prefix_count : messages->size();
        auto message = messages->begin();
        for (std::size_t i = 0; i < size; ++i, ++message)
            visit(*message, i);
        if (record->draft)
            visit(&record->draft->message, size);
    }
    static std::size_t base_extent(Record const* record) noexcept {
        return record->draft ? record->draft->prefix_count : record->turn.messages->size();
    }
    static std::size_t visible_extent(Record const* record) noexcept {
        return base_extent(record) + bool(record->draft);
    }
    static ir::Message const* visible_at(Record const* record, std::size_t position) noexcept {
        return position < base_extent(record) ? (*record->turn.messages)[position]
                                              : &record->draft->message;
    }
    void prune_conversation_stamps() noexcept {
        for (auto turn = conversation_stamps_.begin(); turn != conversation_stamps_.end();) {
            auto record = current_->index.find(turn->first);
            if (record == current_->index.end() || !visible_extent(&*record->second)) {
                conversation_stamps_.erase(turn++);
                continue;
            }
            auto* stamps = &turn->second;
            for (auto it = stamps->begin(); it != stamps->end(); ++it)
                it->second.present = false;
            visit_visible(&*record->second, [stamps](ir::Message const* message, std::size_t) {
                auto stamp = stamps->find(message->message_id);
                if (stamp != stamps->end())
                    stamp->second.present = true;
            });
            for (auto it = stamps->begin(); it != stamps->end();)
                if (!it->second.present)
                    stamps->erase(it++);
                else
                    ++it;
            if (stamps->empty())
                conversation_stamps_.erase(turn++);
            else
                ++turn;
        }
    }
    static bool closed_at(Record const* record, std::size_t end) noexcept {
        auto base = base_extent(record);
        if (end <= base)
            return record->protocol.closed[end];
        return record->protocol.closed[base] &&
               !read_range::any(record->draft->message.parts.begin(),
                                record->draft->message.parts.end(), [](ir::Part const* part) {
                                    return std::holds_alternative<ir::ToolCall>(*part);
                                });
    }
    static std::size_t complete_extent(Record const* record) noexcept {
        auto base = base_extent(record);
        auto complete = std::min(base, record->protocol.complete_extent);
        return complete + (complete == base && record->draft &&
                           record->draft->message.state == ir::State::complete);
    }
    static std::size_t closed_response_prefix(Record const* record, std::size_t floor) noexcept {
        auto end = complete_extent(record);
        while (end > floor && !closed_at(record, end))
            --end;
        while (end > floor && visible_at(record, end - 1)->role == ir::Role::user)
            --end;
        return std::max(end, floor);
    }
    // Seek from the closer end. In the warm suffix case, never walk L's nodes.
    auto position_at(std::size_t offset) const {
        if (offset <= current_->records.size() / 2)
            return std::next(current_->records.cbegin(), static_cast<std::ptrdiff_t>(offset));
        return std::prev(current_->records.cend(),
                         static_cast<std::ptrdiff_t>(current_->records.size() - offset));
    }
    static SubmissionSpan pin_span(Record const* record, std::size_t begin, std::size_t end) {
        auto base = base_extent(record);
        return {record->turn.messages, std::min(begin, base), std::min(end, base),
                end > base ? std::optional<ir::Message>(record->draft->message) : std::nullopt};
    }
    static visibility::Facts build_view(Record const* record, bool settled) {
        return visibility::index(&record->turn.metadata, settled,
                                 [record](auto fn) { visit_visible(record, fn); });
    }
    // Metadata object ordering is not semantic IR identity. Avoid re-dumping
    // the frozen preamble on every R record mutation or portable restoration.
    static bool equivalent_json(ir::Json const* left, ir::Json const* right) noexcept {
        if (left->is_object() && right->is_object()) {
            if (left->size() != right->size())
                return false;
            for (auto item = left->begin(); item != left->end(); ++item) {
                auto found = right->find(item.key());
                if (found == right->end() || !equivalent_json(&item.value(), &*found))
                    return false;
            }
            return true;
        }
        if (left->is_array() && right->is_array()) {
            if (left->size() != right->size())
                return false;
            for (std::size_t i = 0; i < left->size(); ++i)
                if (!equivalent_json(&(*left)[i], &(*right)[i]))
                    return false;
            return true;
        }
        return left->type() == right->type() && *left == *right;
    }

    // The stable prompt is part of L1's durable record, not a separately
    // persisted cache. A root epoch (incarnation + compact generation) has
    // exactly one immutable value. Prepare validates before record publication.
    static bool canonical_legacy_instructions(ir::Json const* stable) {
        if (!stable->is_array() || stable->empty())
            return false;
        for (auto value = (*stable).cbegin(); value != (*stable).cend(); ++value) {
            auto decoded = ir::decode_message(*value);
            auto* message = std::get_if<ir::Message>(&decoded);
            if (!message ||
                (message->role != ir::Role::system && message->role != ir::Role::developer) ||
                message->replay ||
                !read_range::all(
                    message->parts.begin(), message->parts.end(),
                    [](auto const* part) { return std::holds_alternative<ir::Text>(*part); }))
                return false;
            auto encoded = ir::encode_message(&*message);
            auto* canonical = std::get_if<ir::Json>(&encoded);
            if (!canonical || *canonical != *value)
                return false;
        }
        return true;
    }

    void add_preambles(Data* candidate) noexcept {
        current_->legacy_candidates += candidate->legacy_candidates;
        current_->preambles.merge(candidate->preambles);
        for (auto it = candidate->preambles.cbegin(); it != candidate->preambles.cend(); ++it)
            current_->preambles.find(it->first)->second.count += it->second.count;
    }
    void remove_preamble(Record const* record) noexcept {
        if (record->legacy_candidate)
            --current_->legacy_candidates;
        if (record->preamble_epoch.empty())
            return;
        auto found = current_->preambles.find(record->preamble_epoch);
        if (--found->second.count == 0)
            current_->preambles.erase(found);
    }

    // Tool success follows the actual paired call, not the outer call_tool
    // wrapper. Count at most once per retained turn. No hot query visits IR.
    static std::string_view trim_alias(std::string_view value) noexcept {
        auto begin = value.find_first_not_of(" \t\r\n\v\f");
        if (begin == value.npos)
            return {};
        return value.substr(begin, value.find_last_not_of(" \t\r\n\v\f") - begin + 1);
    }
    // Python recognizes call_tool after Unicode whitespace stripping, then
    // strips ASCII whitespace from the actual invocation alias.
    static std::string_view invoked_alias(ir::ToolCall const* call) noexcept {
        auto alias = trim_alias(call->name);
        if (alias != "call_tool") {
            if (alias.empty())
                return alias;
            auto may_be_unicode_space = [](char byte) noexcept {
                auto ch = static_cast<unsigned char>(byte);
                return ch >= 0x80 || (ch >= 0x1c && ch <= 0x1f);
            };
            if (!may_be_unicode_space(alias.front()) && !may_be_unicode_space(alias.back()))
                return alias;
            auto [start, count] = utf8::trim_extent(alias);
            if (alias.substr(start, count) != "call_tool")
                return alias;
        }
        auto name = call->arguments.find("name");
        auto found = name == call->arguments.end() ? call->arguments.find("alias") : name;
        if (found == call->arguments.end() || !found->is_string())
            return {};
        return trim_alias(found->get_ref<std::string const&>());
    }
    static void index_record(Record* record) {
        auto const* turn = &record->turn;
        std::map<std::string_view, std::string_view, std::less<>> calls;
        record->has_retained_results = turn->metadata.contains("compact_retained_result_refs");
        std::size_t m = 0;
        for (auto message : *turn->messages) {
            record->has_snapshot_references |= message->metadata.contains("result_snapshots");
            if (turn->state != TurnState::active) {
                record->has_effort_window |=
                    message->replay && message->replay->payload.contains("_pal_compaction");
                record->has_effort_update |= message->controls.has_effort();
            }
            for (std::size_t p = 0; p < message->parts.size(); ++p) {
                auto const* part = &message->parts[p];
                if (auto* result = std::get_if<ir::ToolResult>(part);
                    result && !result->snapshot_refs.empty())
                    record->has_snapshot_references = true;
                if (turn->state != TurnState::active &&
                    (std::holds_alternative<ir::ToolResult>(*part) ||
                     std::holds_alternative<ir::ArtifactRef>(*part)))
                    record->settled_references.push_back({m, p});
                if (auto* call = std::get_if<ir::ToolCall>(part)) {
                    auto alias = invoked_alias(&*call);
                    if (!alias.empty())
                        calls.emplace(call->call_id, alias);
                }
            }
            ++m;
        }
        for (auto message : *turn->messages)
            for (auto part_it = (message->parts).begin(); part_it != (message->parts).end();
                 ++part_it) {
                auto* part = &*part_it;
                auto* evidence = std::get_if<ir::ToolResult>(part);
                if (!evidence || !evidence->ok)
                    continue;
                auto call = calls.find(evidence->call_id);
                if (call != calls.end())
                    record->successful_tools.emplace(call->second);
            }
        if (turn->state != TurnState::active)
            record->settled_view.emplace(build_view(record, true));
    }
    // Candidate nodes are allocated during prepare. Publication only moves
    // nodes or updates counts, just like the record/index publication.
    void add_successes(Data* candidate) noexcept {
        current_->successes.merge(candidate->successes);
        for (auto it = candidate->successes.cbegin(); it != candidate->successes.cend(); ++it)
            current_->successes.find(it->first)->second += it->second;
    }
    void remove_successes(Record const* old) noexcept {
        for (auto alias = old->successful_tools.cbegin(); alias != old->successful_tools.cend();
             ++alias) {
            auto found = current_->successes.find(*alias);
            if (--found->second == 0)
                current_->successes.erase(found);
        }
    }

    // Publish the draft snapshot lazily, from the table owner only.
    [[nodiscard]] static SeriesResult visible_series(Record* record) {
        if (!record->draft)
            return record->turn.messages;
        auto* round = &*record->draft;
        if (round->snapshot)
            return *round->snapshot;
        std::vector<ir::Message> tail;
        tail.push_back(round->message);
        auto sealed =
            record->turn.messages.append_to_prefix(round->prefix_count, transfer::move(tail));
        if (std::holds_alternative<ir::Error>(sealed))
            return table_error(std::get<ir::Error>(transfer::move(sealed)));
        return round->snapshot.emplace(std::get<MessageSeries>(transfer::move(sealed)));
    }
    enum class UpdateIssue { none, role, result, duplicate };
    static TableOutcome update_error(UpdateIssue issue) {
        switch (issue) {
        case UpdateIssue::role:
            return {TableCode::schema, "only assistant messages can be streamed"};
        case UpdateIssue::result:
            return {TableCode::schema, "tool result inside assistant stream"};
        case UpdateIssue::duplicate:
            return {TableCode::schema, "duplicate tool call inside assistant stream"};
        case UpdateIssue::none:
            return {};
        }
        return {TableCode::invalid, "invalid stream validation outcome"};
    }
    [[nodiscard]] static UpdateIssue check_update(RoundDraft const* round,
                                                  ir::Message const* message) {
        if (message->role != ir::Role::assistant)
            return UpdateIssue::role;
        std::set<std::string_view> calls;
        for (auto part_it = (message->parts).begin(); part_it != (message->parts).end();
             ++part_it) {
            auto* part = &*part_it;
            if (std::holds_alternative<ir::ToolResult>(*part))
                return UpdateIssue::result;
            if (auto* call = std::get_if<ir::ToolCall>(part);
                call &&
                (!calls.insert(call->call_id).second || round->calls.contains(call->call_id)))
                return UpdateIssue::duplicate;
        }
        return UpdateIssue::none;
    }
    using DraftResult = std::variant<RoundDraft, TableOutcome>;
    [[nodiscard]] static DraftResult prepare_round(Turn const* base, std::uint64_t base_token,
                                                   ir::Message message) {
        if (base->state != TurnState::active)
            return TableOutcome{TableCode::invalid, "late stream on closed turn"};
        if (base->revision == std::numeric_limits<std::uint64_t>::max())
            return TableOutcome{TableCode::exhausted, "turn revision exhausted"};
        auto const* messages = base->messages.view();
        std::size_t prefix = messages->size();
        bool found = false;
        std::size_t position = 0;
        for (auto prior : *messages) {
            if (prior->message_id == message.message_id) {
                if (found || position + 1 != messages->size() || prior->role != ir::Role::assistant)
                    return TableOutcome{TableCode::schema,
                                        "cannot stream into frozen round or non-assistant record"};
                found = true;
                prefix = position;
            }
            ++position;
        }
        RoundDraft draft{base_token, base->revision + 1, prefix, {}, transfer::move(message), {}};
        std::set<std::string_view> results;
        auto prior = messages->begin();
        for (std::size_t i = 0; i < prefix; ++i, ++prior)
            for (auto part_it = ((*prior)->parts).begin(); part_it != ((*prior)->parts).end();
                 ++part_it) {
                auto* part = &*part_it;
                if (auto* call = std::get_if<ir::ToolCall>(part);
                    call && !draft.calls.insert(call->call_id).second)
                    return TableOutcome{TableCode::schema, "duplicate call in round prefix"};
                if (auto* result = std::get_if<ir::ToolResult>(part);
                    result && !results.insert(result->call_id).second)
                    return TableOutcome{TableCode::schema, "duplicate result in round prefix"};
            }
        if (draft.calls.size() != results.size())
            return TableOutcome{TableCode::schema, "cannot start round with unresolved calls"};
        for (auto id : results)
            if (!draft.calls.contains(id))
                return TableOutcome{TableCode::schema, "orphan result in round prefix"};
        auto checked = update_error(check_update(&draft, &draft.message));
        if (!checked)
            return checked;
        return draft;
    }
    [[nodiscard]] static bool retire(Record* record) noexcept {
        if (!record->phase.open())
            return !record->draft;
        if (!record->phase.dispatch<RoundMachine::Event::Retire>())
            return false;
        record->draft.reset();
        return true;
    }

    [[nodiscard]] TableOutcome fragment_admission(Record const* record) const noexcept {
        if (record->turn.state != TurnState::active)
            return {TableCode::invalid, "late stream on closed turn"};
        if (!next_token_ || epoch_ == std::numeric_limits<std::uint64_t>::max())
            return {TableCode::exhausted, "turn identity exhausted"};
        if (record->phase.open() != record->draft.has_value())
            return {TableCode::invalid, "incoherent streaming round"};
        return {};
    }
    static void append_delta(ir::Message* message, ir::AssistantDelta const* delta) {
        transfer::inspect(delta, [message](auto const* value) {
            using T = std::remove_cvref_t<decltype(*value)>;
            if constexpr (std::is_same_v<T, ir::Text>) {
                if (!message->parts.empty())
                    if (auto* previous = std::get_if<ir::Text>(&message->parts.back())) {
                        previous->text.append(value->text);
                        return;
                    }
                message->parts.emplace_back(*value);
            } else if constexpr (std::is_same_v<T, ir::Reasoning>) {
                if (!message->parts.empty())
                    if (auto* previous = std::get_if<ir::Reasoning>(&message->parts.back());
                        previous && previous->redacted == value->redacted) {
                        previous->text.append(value->text);
                        return;
                    }
                message->parts.emplace_back(*value);
            } else if constexpr (std::is_same_v<T, ir::ToolCall>) {
                message->parts.emplace_back(*value);
                message->semantic_kind.assign("assistant_tool_call");
            } else {
                std::get<ir::ProviderItemReceipts>(message->owner.committed_items)
                    .push_back({value->item_id, value->kind});
            }
        });
    }
    static void index_delta(RoundDraft* round, ir::AssistantDelta const* delta) {
        if (auto* call = std::get_if<ir::ToolCall>(delta))
            round->delta_calls.insert(call->call_id);
        else if (auto* item = std::get_if<ir::AssistantItemCommit>(delta))
            round->delta_items.insert(item->item_id);
    }
    [[nodiscard]] TableLookup accept_fragment(Record* record, ir::Message message) {
        if (record->draft && record->draft->message.message_id == message.message_id) {
            auto* round = &*record->draft;
            auto checked = update_error(check_update(round, &message));
            if (!checked)
                return {checked, {}};
            if (round->revision == std::numeric_limits<std::uint64_t>::max())
                return {{TableCode::exhausted, "turn revision exhausted"}, {}};
            if (!record->phase.dispatch<RoundMachine::Event::Update>())
                return {{TableCode::invalid, "illegal round update"}, {}};
            record->draft.emplace(RoundDraft{round->base_token,
                                             round->revision + 1,
                                             round->prefix_count,
                                             std::exchange(round->calls, {}),
                                             transfer::move(message),
                                             {}});
        } else {
            std::optional<Turn> reanchored;
            if (record->draft) {
                auto batch = visible_series(record);
                if (std::holds_alternative<TableOutcome>(batch))
                    return {std::get<TableOutcome>(transfer::move(batch)), {}};
                reanchored.emplace(Turn{record->turn.id, record->turn.state,
                                        record->draft->revision, record->turn.metadata,
                                        std::get<MessageSeries>(transfer::move(batch)),
                                        record->turn.conversation});
            }
            auto prepared = prepare_round(&(reanchored ? *reanchored : record->turn), record->token,
                                          transfer::move(message));
            if (std::holds_alternative<TableOutcome>(prepared))
                return {std::get<TableOutcome>(transfer::move(prepared)), {}};
            if (reanchored)
                record->protocol.closed.reserve(base_extent(record) + 2);
            bool accepted = reanchored ? record->phase.dispatch<RoundMachine::Event::Advance>()
                                       : record->phase.dispatch<RoundMachine::Event::Start>();
            if (!accepted)
                return {{TableCode::invalid, "illegal round admission"}, {}};
            if (reanchored) {
                auto closure = closed_at(record, visible_extent(record));
                auto complete = complete_extent(record);
                record->protocol.closed.resize(base_extent(record) + 1);
                record->protocol.closed.push_back(closure);
                record->protocol.complete_extent = complete;
                record->turn.revision = reanchored->revision;
                record->turn.messages.publish(std::exchange(reanchored->messages, {}));
            }
            record->draft.emplace(std::get<RoundDraft>(transfer::move(prepared)));
        }
        ++epoch_;
        record->token = next_token_++;
        return {{}, {record->token}};
    }

  public:
    explicit TurnTable(TableNumber initial,
                       HistoricalArtifactProjection artifact_projection) noexcept
        : artifact_projection_(artifact_projection), epoch_(initial.value) {}
    TurnTable() noexcept : TurnTable({}, HistoricalArtifactProjection::refuse) {}

    explicit TurnTable(TableNumber initial) noexcept
        : TurnTable(transfer::move(initial), HistoricalArtifactProjection::refuse) {}

    [[nodiscard]] HistoricalArtifactProjection artifact_projection() const noexcept {
        return artifact_projection_;
    }
    TurnTable(TurnTable const&) = delete;
    TurnTable& operator=(TurnTable const&) = delete;
    [[nodiscard]] TableSummaryIdentity summary_identity() const {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        auto result = current_->summary;
        if (result.turn_id.empty())
            return {{}, transfer::move(result)};
        auto record = current_->index.find(result.turn_id);
        if (record == current_->index.end())
            return {{TableCode::schema, "missing summary owner record"}};
        // Direct active-record mutations may change its token without replacing
        // a table node. Re-read that exact record only, never the settled range.
        if (record->second->token != result.token)
            return {{}, summary_in(&*record->second)};
        return {{}, transfer::move(result)};
    }
    [[nodiscard]] ModelContinuityState model_continuity_state(SubmissionPosition cut) const {
        auto summary = summary_identity();
        if (!summary.outcome)
            return {summary.outcome};
        auto identity = transfer::move(summary).value;
        if (identity.source_id.empty())
            return {{}, transfer::move(identity)};
        auto found = current_->index.find(identity.turn_id);
        if (found == current_->index.end() || found->second->draft ||
            found->second->turn.state == TurnState::active ||
            identity.position >= found->second->turn.messages->size())
            return {{TableCode::schema, "missing closed model continuity source"}};
        auto const* record = &*found->second;
        auto const* seed = (*record->turn.messages)[identity.position];
        if (seed->replay && seed->replay->payload.contains("_pal_compaction"))
            return {{}, transfer::move(identity), true};
        if (cut.whole > current_->records.size())
            return {{TableCode::invalid, "model continuity cut outside history"}};
        auto included = prefix_contains_turn(identity.turn_id, cut);
        if (!included.outcome)
            return {included.outcome};
        if (included.seen)
            return {{}, transfer::move(identity), true};
        std::string anchor;
        if (auto found = record->turn.metadata.find("continuity_anchor");
            found != record->turn.metadata.end() && !found->is_null()) {
            if (!found->is_string())
                return {{TableCode::unsupported, "noncanonical model continuity anchor"}};
            anchor.assign(found->get<std::string>());
        }
        return {{}, transfer::move(identity), false, transfer::move(anchor)};
    }
    [[nodiscard]] SummaryPresentation read_summary(std::string turn, std::string source,
                                                   TableNumber expected) const {
        auto identity = summary_identity();
        if (!identity.outcome)
            return {identity.outcome};
        auto const* value = &identity.value;
        if (value->turn_id != turn || value->source_id.empty() || value->source_id != source ||
            value->token != expected.value)
            return {{TableCode::stale, "summary identity changed"}};
        auto record = current_->index.find(turn);
        if (record == current_->index.end())
            return {{TableCode::schema, "missing summary owner record"}};
        return summary_presentation((*record->second->turn.messages)[value->position],
                                    &record->second->turn.metadata);
    }
    [[nodiscard]] TableIdRange index_range(RecordRange range) const {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        auto total = current_->records.size();
        auto bound = [size = static_cast<std::ptrdiff_t>(total)](std::ptrdiff_t x) {
            return static_cast<std::size_t>(x < 0 ? std::max(std::ptrdiff_t{0}, size + x)
                                                  : std::min(size, x));
        };
        auto first = bound(range.start), last = bound(range.stop);
        TableIdRange result{{}, total};
        if (first >= last)
            return result;
        result.ids.reserve(last - first);
        auto it = position_at(first);
        for (auto n = first; n < last; ++n, ++it)
            result.ids.push_back(it->turn.id);
        return result;
    }
    [[nodiscard]] TableIdentity identity() const noexcept {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        if (!table_id_)
            return {{TableCode::exhausted, "history table identity exhausted"}};
        return {{}, table_id_};
    }
    [[nodiscard]] TableIndex index() const {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}, {}};
        TableIndex result;
        result.keys.reserve(current_->records.size());
        for (auto r = current_->records.cbegin(); r != current_->records.cend(); ++r)
            result.keys.push_back({r->turn.id, r->token});
        return result;
    }
    [[nodiscard]] TableContext view_context(std::string_view id, TableNumber token,
                                            bool settled) const {
        auto key = lookup(id);
        if (!key.outcome)
            return {key.outcome};
        if (key.token.value != token.value)
            return {{TableCode::stale, "context record changed"}};
        auto const* record = &*current_->index.find(id)->second;
        auto facts =
            settled && record->settled_view ? *record->settled_view : build_view(record, settled);
        if (facts.code != visibility::Code::ok)
            return {{TableCode::schema, "invalid context visibility metadata"}};
        return {{}, transfer::move(facts)};
    }
    [[nodiscard]] TableRoundSafety round_safety(std::string_view id) const {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        auto found = current_->index.find(id);
        if (found == current_->index.end() || found->second->turn.state != TurnState::active)
            return {{}, {visibility::RoundCode::missing_active, {}}};
        return {{}, visibility::round_safety([record = &*found->second](auto fn) {
                    visit_visible(record, fn);
                })};
    }
    [[nodiscard]] TablePreambleBatch preamble_batch(std::string_view epoch,
                                                    TableNumber expected) const {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        auto found = current_->preambles.find(epoch);
        if (found == current_->preambles.end() || found->second.token != expected.value)
            return {{TableCode::stale, "frozen preamble token changed"}};
        return {{},
                found->second.value->messages,
                found->second.value->wire,
                found->second.value->plain_instruction};
    }
    // Native cold/warm decision needs identity only, not the compatibility
    // JSON spelling of the pinned instructions.
    [[nodiscard]] TablePreamble preamble_identity(std::string_view epoch) const {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        if (epoch.empty())
            return {{TableCode::invalid, "empty prompt epoch"}};
        auto found = current_->preambles.find(epoch);
        return found == current_->preambles.end() ? TablePreamble{}
                                                  : TablePreamble{{}, {found->second.token}, {}};
    }
    [[nodiscard]] TablePreamble frozen_preamble(std::string_view epoch, TableNumber known) const {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        if (epoch.empty())
            return {{TableCode::invalid, "empty prompt epoch"}};
        auto found = current_->preambles.find(epoch);
        if (found == current_->preambles.end())
            return {};
        return {{},
                {found->second.token},
                found->second.token == known.value
                    ? std::string{}
                    : ir::Json{{"stable", found->second.value->stable},
                               {"sources", found->second.value->sources}}
                          .dump()};
    }

  private:
    // References passed to the visitor stay inside the owner read. Detached
    // callers keep only an identity, checked against the newest eligible record.
    template <class Receipt, class Visit>
    Receipt visit_legacy_prefix(std::string_view incarnation, std::uint64_t generation,
                                std::uint64_t expected, Visit visit) const {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        if (current_->legacy_candidates) {
            auto remaining = current_->legacy_candidates;
            for (auto it = current_->records.rbegin(); it != current_->records.rend() && remaining;
                 ++it) {
                if (!it->legacy_candidate)
                    continue;
                --remaining;
                auto const* state =
                    prompt_context::field(&it->turn.metadata, "prompt_context_state");
                auto const* pin = prompt_context::field(state, "date_pin");
                if (!state->is_object() || !pin->is_object())
                    return {{TableCode::schema, "invalid legacy date pin"}};
                auto epoch = pin->find("epoch");
                if (epoch == pin->end())
                    continue;
                if (!epoch->is_structured() && !epoch->is_string())
                    return {{TableCode::schema, "invalid legacy date epoch"}};
                ir::Json expected_generation = generation;
                if (!epoch->is_array() || epoch->size() != 2 || (*epoch)[0] != incarnation ||
                    !submission_detail::json_equal(&((*epoch)[1]), &expected_generation))
                    continue;
                auto const* stable = prompt_context::field(state, "stable");
                if (!visibility::truthy(stable))
                    continue;
                if (expected && it->token != expected)
                    break;
                return visit(&*it, stable);
            }
        }
        if (expected)
            return {{TableCode::stale, "legacy preamble source changed"}};
        return {};
    }

    [[nodiscard]] EffortRead find_effort_pin(EffortRouteRead route) const {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        for (auto record = current_->records.rbegin(); record != current_->records.rend();
             ++record) {
            auto const* pin = prompt_context::field(&record->turn.metadata, "pal_effort_pin");
            if (route->matches(pin))
                return {{}, *pin};
            if (record->turn.state != TurnState::active && !record->has_effort_window)
                continue;
            for (auto n = visible_extent(&*record); n > 0; --n) {
                auto result = route->read_window_effort<EffortRead>(
                    visible_at(&*record, n - 1), [](ir::Json const* pin) -> EffortRead {
                        auto seed = *pin;
                        wire_json::put(&seed, "epoch", ir::Json::array());
                        return {{}, transfer::move(seed)};
                    });
                if (!result.outcome || result.pin)
                    return result;
            }
        }
        return {};
    }

  public:
    [[nodiscard]] TableBoundaryRead generation_effort(std::string_view id, TableNumber token,
                                                      GenerationEffort policy) const {
        auto key = lookup(id);
        if (!key.outcome)
            return {key.outcome};
        if (key.token.value != token.value)
            return {{TableCode::stale, "generation effort record changed"}};
        auto const* record = &current_->index.find(id)->second->turn;
        if (record->state != TurnState::active)
            return {{TableCode::unsupported, "generation effort requires an active turn"}};
        auto const* local = prompt_context::field(&record->metadata, "pal_effort_pin");
        auto route = lease::access::make_ro(std::as_const(policy.route));
        bool live = route->matches(local);
        auto prior = live ? EffortRead{} : find_effort_pin(route);
        if (!live && (!prior.outcome || !prior.pin))
            return {prior.outcome};
        auto const* pin = &(prior.pin ? *prior.pin : *local);
        auto base = pin->find("base");
        if (base == pin->end())
            return {{TableCode::schema, "missing prior root effort"}};
        if (!EffortPolicy::contains(&policy.levels, &*base))
            return {};
        auto epoch = pin->find("epoch");
        if (epoch != pin->end() && !epoch->is_array() && !epoch->is_object() && !epoch->is_string())
            return {{TableCode::schema, "invalid prior effort epoch"}};
        ir::Json expected_generation = policy.generation;
        if (policy.supports_updates &&
            (epoch == pin->end() || !epoch->is_array() || epoch->size() != 2 ||
             (*epoch)[0] != policy.incarnation ||
             !submission_detail::json_equal(&((*epoch)[1]), &expected_generation))) {
            auto retained = has_effort_update(route, true);
            if (!retained.outcome)
                return {retained.outcome};
            if (!retained.seen) {
                auto effective = pin->find("effective");
                if (effective == pin->end() || !effective->is_string())
                    return {{TableCode::schema, "invalid prior effective effort"}};
                return {{}, *effective->get_ptr<std::string const*>()};
            }
        }
        return {{}, *base->get_ptr<std::string const*>()};
    }
    [[nodiscard]] TablePreamble legacy_preamble(std::string_view incarnation,
                                                TableNumber generation, TableNumber expected,
                                                bool materialize) const {
        return visit_legacy_prefix<TablePreamble>(
            incarnation, generation.value, expected.value,
            [materialize](Record const* record, ir::Json const* stable) -> TablePreamble {
                return {{},
                        {record->token},
                        materialize || !record->legacy_canonical ? stable->dump() : std::string{}};
            });
    }
    [[nodiscard]] TableRead latest_effort_pin(EffortRouteRead route) const {
        auto result = find_effort_pin(transfer::move(route));
        return {result.outcome, result.pin ? result.pin->dump() : std::string{}};
    }
    [[nodiscard]] TableSuccess has_effort_update(EffortRouteRead route,
                                                 bool include_window) const noexcept {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        for (auto record = current_->records.cbegin(); record != current_->records.cend();
             ++record) {
            if (record->turn.state != TurnState::active && !record->has_effort_update &&
                !(include_window && record->has_effort_window))
                continue;
            for (std::size_t i = 0, end = visible_extent(&*record); i < end; ++i) {
                auto const* message = visible_at(&*record, i);
                if (auto* update = std::get_if<ir::EffortUpdate>(&message->controls.effort);
                    update && route->matches(&*update))
                    return {{}, true};
                if (auto* old = std::get_if<ir::MalformedEffortUpdate>(&message->controls.effort);
                    old && old->historical_binding && route->matches(&*old->historical_binding))
                    return {{}, true};
                if (!include_window)
                    continue;
                auto result = route->read_window_effort<TableSuccess>(
                    message, [](ir::Json const* pin) -> TableSuccess {
                        auto base = pin->find("base"), effective = pin->find("effective");
                        if (base == pin->end() || effective == pin->end())
                            return {{TableCode::schema, "incomplete replay effort pin"}};
                        return {{}, !submission_detail::json_equal(&*base, &*effective)};
                    });
                if (!result.outcome || result.seen)
                    return result;
            }
        }
        return {};
    }
    [[nodiscard]] TableSuccess has_successful_tool(std::string_view alias) const noexcept {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        if (alias.empty())
            return {{TableCode::invalid, "empty tool alias"}};
        return {{}, current_->successes.contains(alias)};
    }
    [[nodiscard]] TableSuccess is_active(std::string_view id) const noexcept {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        auto found = current_->index.find(id);
        return {{},
                found != current_->index.end() && found->second->turn.state == TurnState::active};
    }
    [[nodiscard]] TableSuccess prefix_contains_turn(std::string_view id,
                                                    SubmissionPosition cut) const {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        auto size = current_->records.size();
        if (cut.intra && cut.whole >= size)
            return {{TableCode::invalid, "intra-turn cut outside history"}};
        auto found = current_->index.find(id);
        if (found == current_->index.end())
            return {{}, false};
        auto it = current_->records.cbegin();
        for (std::size_t i = 0; i < cut.whole && it != current_->records.cend(); ++i, ++it)
            if (it == found->second)
                return {{}, true};
        return {{}, cut.intra && it == found->second && cut.intra <= visible_extent(&*it)};
    }
    [[nodiscard]] TableSuccess contains_message(std::string_view id,
                                                std::string_view identity) const noexcept {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        auto found = current_->index.find(id);
        if (found == current_->index.end() || identity.empty())
            return {{}, false};
        auto const* record = &*found->second;
        for (auto n = visible_extent(record); n > 0; --n)
            if (visible_at(record, n - 1)->message_id == identity)
                return {{}, true};
        return {{}, false};
    }
    // The summary is always the first new record of the compact install.
    // Its prospective token is rechecked before publication, never reserved here.
    [[nodiscard]] std::uint64_t compact_summary_token() const noexcept {
        return on_owner() ? next_token_ : 0;
    }
    [[nodiscard]] InitialSnapshotReferences initial_snapshot_references() const {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        InitialSnapshotReferences batch{{}, {epoch_}};
        for (auto record = current_->records.cbegin(); record != current_->records.cend();
             ++record) {
            if (!record->has_snapshot_references && record->turn.state != TurnState::active)
                continue;
            auto messages = std::views::iota(std::size_t{0}, visible_extent(&*record)) |
                            std::views::transform([record](std::size_t i) -> ir::Message const* {
                                return visible_at(&*record, i);
                            });
            // Legacy admission used Python iteration over this field, including non-array shapes.
            if (std::ranges::any_of(messages, [](auto const* message) {
                    auto field = message->metadata.find("result_snapshots");
                    return field != message->metadata.end() && !field->is_array();
                })) {
                batch.rows.emplace_back(record->turn.id);
                continue;
            }
            auto refs = tool_reference_facts(record->turn.id, transfer::move(messages));
            if (std::holds_alternative<TableOutcome>(refs))
                return {std::get<TableOutcome>(transfer::move(refs))};
            auto pin = std::get<ToolReferencePin>(transfer::move(refs));
            if (pin.value->legacy)
                batch.rows.emplace_back(record->turn.id);
            else if (!pin.value->refs.empty())
                batch.rows.emplace_back(transfer::move(pin));
        }
        return batch;
    }
    [[nodiscard]] TableOutcome check_snapshot_epoch(TableNumber expected) const noexcept {
        if (!on_owner())
            return {TableCode::wrong_owner, "foreign turn owner"};
        if (epoch_ != expected.value)
            return {TableCode::stale, "history changed while binding snapshot references"};
        return {};
    }
    template <class Part>
    [[nodiscard]] CompactReferences compact_references(std::size_t first) const {
        static_assert(std::is_same_v<Part, ir::ToolResult> ||
                      std::is_same_v<Part, ir::ArtifactRef>);
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        if (first > current_->records.size())
            return {{TableCode::invalid, "logical reference range outside history"}};
        CompactReferences result;
        // Views live only during this synchronous read of the owned record nodes.
        std::set<std::string_view> seen;
        auto append = [seen = &seen, result = &result](std::string_view id) {
            if (seen->insert(id).second)
                result->ids.emplace_back(id);
        };
        auto visit = [append](ir::Part const* part) {
            if (auto* ref = std::get_if<Part>(part)) {
                if constexpr (std::is_same_v<Part, ir::ToolResult>)
                    append(ref->call_id);
                else {
                    auto [start, size] = utf8::trim_extent(ref->artifact_id);
                    auto id = std::string_view(ref->artifact_id).substr(start, size);
                    if (!id.empty() && !id.starts_with("unavailable:"))
                        append(id);
                }
            }
        };
        std::size_t at = 0;
        for (auto record = current_->records.cbegin(); record != current_->records.cend();
             ++record) {
            if (at++ < first)
                continue;
            if (record->turn.state == TurnState::active) {
                visit_visible(&*record, [visit](ir::Message const* message, std::size_t) {
                    for (auto it = message->parts.begin(); it != message->parts.end(); ++it)
                        visit(&*it);
                });
            } else {
                for (auto pos : record->settled_references)
                    visit(&(*record->turn.messages)[pos.message]->parts[pos.part]);
            }
            if constexpr (std::is_same_v<Part, ir::ToolResult>) {
                if (!record->has_retained_results)
                    continue;
                auto const* refs = &*record->turn.metadata.find("compact_retained_result_refs");
                if (!visibility::truthy(refs))
                    continue;
                if (refs->is_array() && std::ranges::all_of(*refs, &ir::Json::is_string)) {
                    for (auto ref = (*refs).cbegin(); ref != (*refs).cend(); ++ref)
                        append(ref->template get_ref<std::string const&>());
                } else {
                    // Older metadata used Python iteration and str() over frozen JSON.
                    result.legacy.push_back({result.ids.size(), refs->dump()});
                }
            }
        }
        return result;
    }
    template <class Part> [[nodiscard]] CompactReferences compact_references() const {
        return compact_references<Part>(0);
    }

    [[nodiscard]] std::variant<LogicalResultCut, TableOutcome>
    logical_result_cut(std::optional<std::uint64_t> whole) const {
        if (!on_owner())
            return TableOutcome{TableCode::wrong_owner, "foreign turn owner"};
        if (whole && *whole > current_->records.size())
            return TableOutcome{TableCode::invalid, "logical retirement cut outside history"};
        auto before = compact_references<ir::ToolResult>();
        auto remaining = compact_references<ir::ToolResult>(whole ? static_cast<std::size_t>(*whole)
                                                                  : current_->records.size());
        if (!before.outcome)
            return before.outcome;
        if (!remaining.outcome)
            return remaining.outcome;
        if (!before.legacy.empty() || !remaining.legacy.empty())
            return TableOutcome{TableCode::unsupported, "legacy result reference identity"};
        for (auto id = before.ids.cbegin(); id != before.ids.cend(); ++id) {
            auto [start, count] = utf8::trim_extent(*id);
            if (id->empty() || start || count != id->size())
                return TableOutcome{TableCode::schema, "ambiguous logical result identity"};
        }
        std::set<std::string_view> kept;
        for (auto id = remaining.ids.cbegin(); id != remaining.ids.cend(); ++id)
            kept.emplace(*id);
        std::vector<std::string> removed;
        for (auto it = before.ids.cbegin(); it != before.ids.cend(); ++it)
            if (!kept.contains(*it))
                removed.push_back(*it);
        return LogicalResultCut{table_id_, epoch_, whole, transfer::move(before).ids,
                                transfer::move(removed)};
    }
    [[nodiscard]] std::variant<LogicalResultCut, TableOutcome> logical_result_cut() const {
        return logical_result_cut({});
    }

    [[nodiscard]] ConversationStampRead conversation_stamp(std::string id, std::string message,
                                                           ir::ConversationAnnotation offered) {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}, {}};
        auto record = current_->index.find(id);
        if (record == current_->index.end())
            return {{TableCode::missing, "turn absent"}, {}};
        if (record->second->turn.state != TurnState::active)
            return {{TableCode::invalid, "conversation stamp requires an active turn"}, {}};
        if (!record->second->turn.conversation.tracked())
            return {};
        if (message.empty())
            return {{TableCode::schema, "empty conversation message identity"}, {}};
        auto previous = conversation_stamps_.find(id);
        if (previous != conversation_stamps_.end()) {
            auto stamp = previous->second.find(message);
            if (stamp != previous->second.end())
                return {{}, stamp->second.value};
        }
        // A restored draft already has its original stamp; preserve it instead
        // of making a subsequent fragment appear to belong to a new day.
        auto const* row = &*record->second;
        if (row->draft && row->draft->message.message_id == message &&
            ir::conversation_truthy(&row->draft->message.owner.conversation.timestamp))
            transfer::install(&offered, row->draft->message.owner.conversation.timestamp);
        if (!ir::conversation_truthy(&offered)) {
            auto now = persistence::archive_calendar::now();
            if (!now)
                return {{TableCode::invalid, "conversation clock unavailable"}, {}};
            offered.emplace<std::string>(std::exchange(now->recorded_at, {}));
        }
        auto* stamps = &conversation_stamps_[transfer::move(id)];
        auto stamp =
            stamps->try_emplace(transfer::move(message), ConversationStamp{transfer::move(offered)})
                .first;
        return {{}, stamp->second.value};
    }
    [[nodiscard]] ConversationMembership
    conversation_membership(ConversationKeys const* keys) const {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        ConversationMembership result{};
        std::size_t count = keys->rows.size();
        for (auto row = keys->rows.cbegin(); row != keys->rows.cend(); ++row)
            count += row->messages.size();
        result.present.reserve(count);
        std::unordered_map<std::string_view, bool> wanted;
        for (auto row = keys->rows.cbegin(); row != keys->rows.cend(); ++row) {
            auto found = current_->index.find(row->turn);
            auto extent = found == current_->index.end() ? 0 : visible_extent(&*found->second);
            result.present.push_back(extent != 0);
            if (!extent || row->messages.empty()) {
                result.present.insert(result.present.end(), row->messages.size(), 0);
                continue;
            }
            wanted.clear();
            for (auto id = row->messages.cbegin(); id != row->messages.cend(); ++id)
                wanted.emplace(*id, false);
            auto remaining = wanted.size();
            while (extent && remaining) {
                auto match = wanted.find(visible_at(&*found->second, --extent)->message_id);
                if (match != wanted.end() && !std::exchange(match->second, true))
                    --remaining;
            }
            for (auto id = row->messages.cbegin(); id != row->messages.cend(); ++id)
                result.present.push_back(wanted.find(*id)->second);
        }
        return result;
    }
    [[nodiscard]] TableRead identity_at(TableNumber position) const {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        if (position.value >= current_->records.size())
            return {{TableCode::missing, "turn position absent"}};
        return {{}, position_at(static_cast<std::size_t>(position.value))->turn.id};
    }
    [[nodiscard]] TableLookup lookup(std::string_view id) const noexcept {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}, {}};
        auto pos = current_->index.find(id);
        if (pos == current_->index.end())
            return {{TableCode::missing, "unknown turn"}, {}};
        return {{}, {pos->second->token}};
    }
    // Native consumers pin the immutable message batch directly. No JSON or
    // Python object is required, and replacing the table record cannot revoke
    // an already acquired immutable batch.
    [[nodiscard]] std::variant<MessageSeries, TableOutcome> read_messages(std::string_view id,
                                                                          TableNumber token) {
        auto key = lookup(id);
        if (!key.outcome)
            return key.outcome;
        if (key.token.value != token.value)
            return TableOutcome{TableCode::stale, "turn record changed"};
        return visible_series(&*current_->index.find(id)->second);
    }
    // Native projection can consume the stable base span plus the current R
    // message by value. No flattened prefix or compatibility JSON is built.
    [[nodiscard]] std::variant<VisibleMessages, TableOutcome>
    project_messages(std::string_view id, TableNumber token) const {
        auto key = lookup(id);
        if (!key.outcome)
            return key.outcome;
        if (key.token.value != token.value)
            return TableOutcome{TableCode::stale, "turn record changed"};
        auto const* r = &*current_->index.find(id)->second;
        if (r->draft)
            return VisibleMessages{r->turn.messages, r->draft->prefix_count, r->draft->message,
                                   r->draft->revision};
        return VisibleMessages{r->turn.messages, r->turn.messages->size(), {}, r->turn.revision};
    }
    static std::variant<bool, TableOutcome>
    wire_needs_normalization(ir::Message const* message, ProjectionFacts* facts,
                             bool active_generation, HistoricalArtifactProjection artifacts) {
        if (message->state != ir::State::complete)
            return TableOutcome{TableCode::unsupported, "unclosed projection message"};
        // Active requests preserve authored control text. The compact/source
        // path still refuses developer context whose lifetime cannot be proved.
        if (message->role == ir::Role::developer &&
            message->semantic_kind == "pal_prompt_context" &&
            ir::context_author(message) != ir::ContextAuthor::absent &&
            message->instruction_scope != ir::Scope::next_user_message) {
            if (!active_generation || !ir::authored_prompt_context(message))
                return TableOutcome{TableCode::unsupported, "projection requires model metadata"};
            facts->control_exact = false;
        }
        bool unavailable = false;
        for (auto part_it = (message->parts).begin(); part_it != (message->parts).end();
             ++part_it) {
            auto* part = &*part_it;
            if (std::holds_alternative<ir::ArtifactRef>(*part)) {
                // A tool's declared reference is reference material. Where the table has no exposure for
                // artifacts, the request goes on without its content, as the legacy runtime does for a model
                // without vision; the record keeps the reference. A person's attachment is still refused.
                if (artifacts != HistoricalArtifactProjection::unavailable ||
                    message->role != ir::Role::user ||
                    (active_generation && !tool_declared_context(message)))
                    return TableOutcome{TableCode::unsupported,
                                        "projection requires artifact exposure"};
                unavailable = true;
            }
            facts->image |= std::holds_alternative<ir::Image>(*part);
            facts->unbound_reasoning |=
                std::holds_alternative<ir::Reasoning>(*part) && !message->replay;
        }
        if (ir::invalid_model_context(message))
            return TableOutcome{TableCode::unsupported, "invalid authored context identity"};
        facts->effort_update |= message->controls.has_effort();
        facts->observe_replay(message);
        if (message->controls.recovery_replay != ir::RecoveryReplay::none &&
            (!active_generation ||
             message->controls.recovery_replay != ir::RecoveryReplay::preserve ||
             message->role != ir::Role::assistant || !message->replay ||
             message->prompt_region == ir::Region::stable_system ||
             message->prompt_region == ir::Region::settled_history))
            return TableOutcome{TableCode::unsupported, "invalid private recovery replay"};
        return unavailable || detached_model_copy_needed(message);
    }
    static std::variant<bool, TableOutcome> wire_needs_normalization(ir::Message const* message,
                                                                     ProjectionFacts* facts) {
        return wire_needs_normalization(message, facts, false,
                                        HistoricalArtifactProjection::refuse);
    }

    static ir::Message normalized_message(ir::Message const* source) {
        auto view = ir::MetadataView(lease::access::make_ro(std::as_const(*source)),
                                     ir::MetadataSelection::model);
        auto metadata = view.materialize();
        return {source->role,
                source->parts,
                source->message_id,
                source->state,
                source->semantic_kind,
                source->prompt_region,
                source->replay,
                transfer::move(metadata),
                source->instruction_scope,
                ir::projected_context_owner(source),
                source->controls};
    }
    static std::variant<ir::Message, TableOutcome>
    wire_projection(ir::Message const* message, ir::Region region, ProjectionFacts* facts,
                    bool active_generation, HistoricalArtifactProjection artifacts) {
        auto normalization = wire_needs_normalization(message, facts, active_generation, artifacts);
        if (std::holds_alternative<TableOutcome>(normalization))
            return std::get<TableOutcome>(transfer::move(normalization));
        auto value = std::get<bool>(normalization) ? normalized_message(message) : *message;
        value.prompt_region = region;
        if (artifacts == HistoricalArtifactProjection::unavailable && has_artifact_refs(&value))
            return unavailable_artifacts(transfer::move(value));
        return value;
    }
    // The basic native projection uses exactly the settled visibility
    // contract, independent of provider-specific artifact or instruction
    // transformations. It caches an owning typed value by record token;
    // Python never has to serialize this stable batch into the model lane.
    // Warm reads borrow only the immutable published cache. A cache miss
    // needs a new write lease and revalidates the record token before building.
    [[nodiscard]] std::optional<TableProjectionBatch>
    cached_projection(std::string_view id, TableNumber token, ProjectionScope scope) const {
        auto key = lookup(id);
        if (!key.outcome)
            return TableProjectionBatch{key.outcome};
        if (key.token.value != token.value)
            return TableProjectionBatch{{TableCode::stale, "turn record changed"}};
        auto const* record = &*current_->index.find(id)->second;
        auto const* cache = &*record->projections[projection_index(scope)];
        if (record->draft || record->turn.state == TurnState::active)
            return TableProjectionBatch{
                {TableCode::unsupported, "active turn is not a settled projection"}};
        if (cache->token == record->token && cache->projection)
            return TableProjectionBatch{{},         table_id_,         token,
                                        cache->ids, cache->projection, cache->facts};
        return {};
    }
    [[nodiscard]] std::optional<TableProjectionBatch> cached_projection(std::string_view id,
                                                                        TableNumber token) const {
        return cached_projection(id, transfer::move(token), ProjectionScope::ordinary);
    }

    [[nodiscard]] std::optional<TableSeedProjection>
    cached_request_seed(std::string_view id, TableNumber token, ProjectionHead head) const {
        auto key = lookup(id);
        if (!key.outcome)
            return TableSeedProjection{{key.outcome}};
        if (key.token.value != token.value)
            return TableSeedProjection{{{TableCode::stale, "continuity record changed"}}};
        bool valid = transfer::inspect(&head, [](auto const* pin) { return bool(*pin); });
        if (!valid)
            return TableSeedProjection{{{TableCode::invalid, "missing leading projection"}}};
        std::optional<ir::Role> role;
        if (auto batch = std::get_if<ir::MessageBatch>(&head)) {
            if (!(*batch)->empty())
                role.emplace((*batch)->front().role);
        } else {
            for (auto slice : std::get<ir::ActiveInput>(head)->slices())
                if (!slice.messages().empty()) {
                    role.emplace(slice.messages().front().role);
                    break;
                }
        }
        if (role == ir::Role::system || role == ir::Role::developer)
            return TableSeedProjection{
                {{TableCode::unsupported, "continuity follows leading instructions"}}};
        auto const* record = &*current_->index.find(id)->second;
        if (record->draft || record->turn.state == TurnState::active ||
            record->turn.messages->size() != 1 ||
            record->turn.messages->front()->semantic_kind != "runtime_context_summary")
            return TableSeedProjection{
                {{TableCode::unsupported, "continuity requires a standalone seed record"}}};
        if (record->seed_projection && record->seed_projection->wire.token.value == token.value)
            return *record->seed_projection;
        return {};
    }
    template <class Project>
    TableSeedProjection project_request_seed(std::string_view id, TableNumber token,
                                             ProjectionHead head, Project project) {
        if (auto cached = cached_request_seed(id, token, transfer::move(head)))
            return *transfer::move(cached);
        auto* record = &*current_->index.find(id)->second;
        return seal_request_seed(record, token, 0, transfer::move(project));
    }
    // Exact published summary source for the independent history owner.
    // Unlike the compatibility fast path, this is a detached seal: its
    // eventual placement is decided by the selected model projection.
    template <class Project> TableSeedProjection project_summary_seed(Project project) {
        auto summary = summary_identity();
        if (!summary.outcome)
            return {{summary.outcome}};
        auto const* identity = &summary.value;
        if (identity->source_id.empty())
            return {};
        auto* record = &*current_->index.find(identity->turn_id)->second;
        if (record->draft || record->turn.state == TurnState::active ||
            identity->position >= record->turn.messages->size())
            return {{{TableCode::unsupported, "continuity requires a closed summary source"}}};
        auto const* source = (*record->turn.messages)[identity->position];
        if (source->message_id != identity->source_id ||
            source->semantic_kind != "runtime_context_summary")
            return {{{TableCode::schema, "continuity source identity changed"}}};
        if (record->seed_projection && record->seed_projection->wire.token.value == identity->token)
            return *record->seed_projection;
        return seal_request_seed(record, {identity->token}, identity->position,
                                 transfer::move(project));
    }

  private:
    template <class Project>
    TableSeedProjection seal_request_seed(Record* record, TableNumber token, std::size_t position,
                                          Project project) {
        auto message = project((*record->turn.messages)[position]);
        if (std::holds_alternative<TableOutcome>(message))
            return {{std::get<TableOutcome>(transfer::move(message))}};
        std::vector<ir::Message> single;
        single.push_back(std::get<ir::Message>(transfer::move(message)));
        auto raw = ir::NativeValues::seal_messages(transfer::move(single));
        if (std::holds_alternative<ir::Error>(raw))
            return {{table_error(std::get<ir::Error>(transfer::move(raw)))}};
        auto value = std::get<ir::MessageBatch>(transfer::move(raw));
        ProjectionFacts facts;
        auto projected = facts.project(&value->front(), ir::Region::settled_history);
        if (std::holds_alternative<TableOutcome>(projected))
            return {{std::get<TableOutcome>(transfer::move(projected))}};
        std::vector<ir::Message> normalized;
        normalized.push_back(std::get<ir::Message>(transfer::move(projected)));
        auto wire = ir::NativeValues::seal_messages(transfer::move(normalized));
        if (std::holds_alternative<ir::Error>(wire))
            return {{table_error(std::get<ir::Error>(transfer::move(wire)))}};
        TableSeedProjection result{{{},
                                    table_id_,
                                    token,
                                    {value->front().message_id},
                                    std::get<ir::MessageBatch>(transfer::move(wire)),
                                    transfer::move(facts)},
                                   value};
        record->seed_projection.reset(std::make_unique<TableSeedProjection>(result).release());
        return result;
    }

  public:
    template <class Project>
    [[nodiscard]] TableSeedProjection project_selected_request_seed(SelectedSeedRequest input,
                                                                    Project project) {
        if (!on_owner())
            return {{{TableCode::wrong_owner, "foreign turn owner"}}};
        if (!input.valid || !input.facts.token || input.facts.table != table_id_ ||
            input.source.empty())
            return {{{TableCode::invalid, "invalid selected seed query"}}};
        auto summary = summary_identity();
        if (!summary.outcome)
            return {{summary.outcome}};
        auto const* identity = &summary.value;
        if (identity->source_id != input.source)
            return {{{TableCode::stale, "request continuity changed"}}};
        auto* facts = &input.facts;
        if (!facts->selected || facts->turn != identity->turn_id ||
            facts->source != identity->source_id)
            return {{{TableCode::unsupported, "continuity not in settled selection"}}};
        if (facts->summary_token != identity->token)
            return {{{TableCode::stale, "selected continuity record changed"}}};
        if (facts->duplicate)
            return {{{TableCode::unsupported, "duplicate selected continuity"}}};
        auto const* record = &*current_->index.find(identity->turn_id)->second;
        if (identity->position >= record->turn.messages->size())
            return {{{TableCode::schema, "missing selected continuity source"}}};
        auto const* source = (*record->turn.messages)[identity->position];
        bool opaque = source->replay && source->replay->payload.contains("_pal_compaction");
        if (!opaque) {
            if (input.cut.whole > current_->records.size())
                return {{{TableCode::invalid, "request seed cut outside history"}}};
            auto included = prefix_contains_turn(identity->turn_id, input.cut);
            if (!included.outcome)
                return {{included.outcome}};
            if (!included.seen)
                return {{{TableCode::unsupported, "continuity requires anchored placement"}}};
        }
        if (!facts->empty_head)
            return {{{TableCode::schema, "missing selected seed series"}}};
        // Scan only the independently pinned R, never the frozen settled L.
        bool active_nonempty = false, duplicate = false;
        auto const model_seed = "continuity:" + identity->source_id;
        if (input.active) {
            auto observe = [active_nonempty = &active_nonempty, duplicate = &duplicate,
                            model_seed = &model_seed](auto messages) {
                for (auto message : messages) {

                    *active_nonempty = true;
                    *duplicate |= message.message_id == *model_seed;
                }
            };
            if (auto batch = std::get_if<ir::MessageBatch>(&*input.active); batch && *batch)
                observe(ir::MessageRange(*batch));
            else if (auto active = std::get_if<ir::ActiveInput>(&*input.active); active && *active)
                for (auto slice : (*active)->slices())
                    observe(slice.messages());
            else
                return {{{TableCode::invalid, "missing active seed projection"}}};
        }
        if (duplicate)
            return {{{TableCode::unsupported, "duplicate active continuity"}}};
        if (!facts->head && !active_nonempty && input.tail_header)
            return {{{TableCode::unsupported, "continuity follows authored instructions"}}};
        ProjectionHead head = facts->head       ? ProjectionHead(facts->head)
                              : active_nonempty ? *std::exchange(input.active, std::nullopt)
                                                : ProjectionHead(facts->empty_head);
        return project_request_seed(identity->turn_id, {identity->token}, transfer::move(head),
                                    transfer::move(project));
    }
    [[nodiscard]] TableProjectionBatch project_settled(std::string_view id, TableNumber token,
                                                       ProjectionScope scope) {
        auto key = lookup(id);
        if (!key.outcome)
            return {key.outcome};
        if (key.token.value != token.value)
            return {{TableCode::stale, "turn record changed"}};
        auto* record = &*current_->index.find(id)->second;
        auto* cache = &*record->projections[projection_index(scope)];
        if (record->draft || record->turn.state == TurnState::active)
            return {{TableCode::unsupported, "active turn is not a settled projection"}};
        if (cache->token == record->token && cache->projection)
            return {{}, table_id_, token, cache->ids, cache->projection, cache->facts};
        std::set<std::string, std::less<>> excluded;
        auto context = record->turn.metadata.find("prompt_context_state");
        if (context != record->turn.metadata.end()) {
            if (!context->is_object())
                return {{TableCode::schema, "invalid prompt context state"}};
            auto values = context->find("excluded");
            if (values != context->end()) {
                if (!values->is_array())
                    return {{TableCode::schema, "invalid excluded message set"}};
                for (auto value = (*values).cbegin(); value != (*values).cend(); ++value) {
                    if (!value->is_string())
                        return {{TableCode::schema, "invalid excluded message id"}};
                    excluded.emplace(value->get<std::string>());
                }
            }
        }
        std::vector<ir::Message> visible;
        std::vector<std::string> ids;
        ProjectionFacts facts;
        visible.reserve(record->turn.messages->size());
        ids.reserve(record->turn.messages->size());
        for (auto message : *record->turn.messages) {
            if (message->semantic_kind == "runtime_context_summary" ||
                excluded.contains(message->message_id))
                continue;
            auto authored = message->owner.context.author();
            if (message->semantic_kind == "pal_prompt_context" &&
                authored == ir::ContextAuthor::malformed)
                return {{TableCode::unsupported, "noncanonical authored context"}};
            if (message->semantic_kind == "pal_prompt_context" &&
                authored == ir::ContextAuthor::yes) {
                auto context_key = message->owner.context.text(ir::ContextField::key);
                if (context_key &&
                    *context_key ==
                        "reference:memory.prompt.default:memory_current_summary:Conversation summary")
                    continue;
                if (message->role == ir::Role::developer &&
                    message->instruction_scope != ir::Scope::next_user_message)
                    continue;
            }
            if (message->instruction_scope == ir::Scope::next_user_message &&
                scope == ProjectionScope::ordinary) {
                facts.control_exact = false;
                continue;
            }
            facts.control_handoff |=
                (message->replay && message->replay->payload.contains("_pal_compaction")) ||
                (message->semantic_kind != "conversation_continuity" &&
                 message->semantic_kind != "runtime_context_summary");
            if (!message->replay && !facts.control_unbound_opaque)
                facts.control_unbound_opaque = read_range::any(
                    message->parts.begin(), message->parts.end(), [](auto const* part) {
                        auto* reasoning = std::get_if<ir::Reasoning>(part);
                        return reasoning && !reasoning->text.empty();
                    });
            auto projected =
                facts.project(message, ir::Region::settled_history, false, artifact_projection_);
            if (std::holds_alternative<TableOutcome>(projected))
                return {std::get<TableOutcome>(transfer::move(projected))};
            auto value = std::get<ir::Message>(transfer::move(projected));
            ids.push_back(value.message_id);
            visible.push_back(transfer::move(value));
        }
        auto sealed = ir::NativeValues::seal_messages(transfer::move(visible));
        if (std::holds_alternative<ir::Error>(sealed))
            return {table_error(std::get<ir::Error>(transfer::move(sealed)))};
        auto* published = &record->projections[projection_index(scope)].emplace(
            ProjectionCache{record->token, std::get<ir::MessageBatch>(transfer::move(sealed)),
                            transfer::move(ids), transfer::move(facts)});
        return {{}, table_id_, token, published->ids, published->projection, published->facts};
    }
    [[nodiscard]] TableProjectionBatch project_settled(std::string_view id, TableNumber token) {
        return project_settled(id, transfer::move(token), ProjectionScope::ordinary);
    }

    [[nodiscard]] TableOutcome pin_active_record(Record* record) {
        if (record->selected_token == record->token && record->selected_raw &&
            record->selected_raw->value)
            return {};
        auto raw = visible_series(record);
        if (std::holds_alternative<TableOutcome>(raw))
            return std::get<TableOutcome>(transfer::move(raw));
        auto revision = record->draft ? record->draft->revision : record->turn.revision;
        record->selected_raw.emplace(TableSelectionPin{
            flux_foundry::make_lite_ptr<Turn const>(
                Turn{record->turn.id, record->turn.state, revision, record->turn.metadata,
                     std::get<MessageSeries>(transfer::move(raw)), record->turn.conversation}),
            owner_});
        record->selected_token = record->token;
        return {};
    }
    void ensure_active_view(Record* record) {
        if (record->active_view_token != record->token || !record->active_view) {
            record->active_view.emplace(build_view(record, false));
            record->active_view_token = record->token;
            record->prompt_index.reset();
        }
    }
    [[nodiscard]] TableActiveRecord active_record(std::string_view id, TableNumber token,
                                                  bool metadata_facts) {
        auto key = lookup(id);
        if (!key.outcome)
            return {key.outcome};
        if (key.token.value != token.value)
            return {{TableCode::stale, "turn record changed"}};
        auto* record = &*current_->index.find(id)->second;
        if (record->turn.state != TurnState::active)
            return {{TableCode::unsupported, "closed turn is not active"}};
        ensure_active_view(record);
        if (record->active_view->code != visibility::Code::ok)
            return {{TableCode::schema, "invalid active visibility metadata"}};
        auto raw = pin_active_record(record);
        if (!raw)
            return {raw};
        TableActiveRecord facts{.token = token,
                                .revision = record->selected_raw->value->revision,
                                .context = {{}, *record->active_view},
                                .raw = *record->selected_raw};
        if (metadata_facts) {
            TableActiveRecord::MetadataFacts summary{
                record->turn.metadata.contains("pal_effort_pin"), false};
            auto context = record->turn.metadata.find("prompt_context_state");
            if (context != record->turn.metadata.end()) {
                if (!context->is_object())
                    summary.runtime_sources.reset();
                else if (auto sources = context->find("sources"); sources != context->end()) {
                    if (!sources->is_object())
                        summary.runtime_sources.reset();
                    else
                        for (auto it = sources->begin(); it != sources->end(); ++it)
                            if (it.key().starts_with("runtime:")) {
                                summary.runtime_sources.emplace(true);
                                break;
                            }
                }
            }
            facts.metadata.emplace<TableActiveRecord::MetadataFacts>(summary);
        } else
            facts.metadata.emplace<std::string>(
                record->turn.conversation.export_fields(record->turn.metadata).dump());
        facts.raw_ids.reserve(visible_extent(record));
        visit_visible(record, [facts = &facts](ir::Message const* message, std::size_t position) {
            facts->raw_ids.push_back(message->message_id);
            facts->last_role.emplace(message->role);
            if (message->semantic_kind == "pal_prompt_context" &&
                !message->owner.context.truthy(ir::ContextField::history_fact) &&
                message->instruction_scope != ir::Scope::next_user_message)
                facts->excludable.push_back(message->message_id);
            if (read_range::any(message->parts.begin(), message->parts.end(),
                                [](ir::Part const* part) {
                                    return std::holds_alternative<ir::ToolResult>(*part);
                                }))
                facts->result_positions.push_back(position);
        });
        return facts;
    }
    [[nodiscard]] TableActiveRecord active_record(std::string_view id, TableNumber token) {
        return active_record(id, transfer::move(token), false);
    }

    [[nodiscard]] std::optional<TableActiveProjection>
    cached_active_projection(std::string_view id, TableNumber token, ProjectionScope scope,
                             std::string_view dynamic_id) const {
        auto key = lookup(id);
        if (!key.outcome)
            return TableActiveProjection{{key.outcome}};
        if (key.token.value != token.value)
            return TableActiveProjection{{{TableCode::stale, "turn record changed"}}};
        auto const* record = &*current_->index.find(id)->second;
        auto const* cache = &*record->projections[projection_index(scope)];
        if (record->turn.state != TurnState::active)
            return TableActiveProjection{
                {{TableCode::unsupported, "closed turn is not an active projection"}}};
        if (cache->token == record->token && cache->dynamic_id == dynamic_id && cache->active &&
            record->selected_token == record->token && record->selected_raw &&
            record->selected_raw->value)
            return TableActiveProjection{{{}, table_id_, token, cache->ids, {}, cache->facts},
                                         *record->selected_raw,
                                         cache->active};
        return {};
    }
    [[nodiscard]] std::optional<TableActiveProjection>
    cached_active_projection(std::string_view id, TableNumber token) const {
        return cached_active_projection(id, transfer::move(token), ProjectionScope::ordinary, {});
    }

    [[nodiscard]] TableActiveProjection project_active(std::string_view id, TableNumber token,
                                                       ProjectionScope scope,
                                                       std::string_view dynamic_id) {
        auto cached = cached_active_projection(id, token, scope, dynamic_id);
        if (cached)
            return *transfer::move(cached);
        auto* record = &*current_->index.find(id)->second;
        auto* cache = &*record->projections[projection_index(scope)];
        ensure_active_view(record);
        auto const* context = &*record->active_view;
        if (context->code != visibility::Code::ok)
            return {{{TableCode::schema, "invalid active visibility metadata"}}};
        auto raw = pin_active_record(record);
        if (!raw)
            return {{raw}};
        auto const* messages = &record->selected_raw->value->messages;
        ActiveRuns runs;
        std::vector<ir::MessageSlice> slices;
        std::vector<std::string> ids;
        ProjectionFacts facts;
        runs.reserve((*messages)->leaf_count());
        slices.reserve((*messages)->leaf_count());
        ids.reserve(context->messages.size());
        std::size_t cursor = 0;
        while (cursor < context->messages.size()) {
            auto position = context->messages[cursor++].position;
            auto where = (*messages)->locate(position);
            auto const* contents = &*where.batch.get();
            auto const* first = &(*contents)[where.index];
            if (scope == ProjectionScope::ordinary &&
                first->instruction_scope == ir::Scope::next_user_message)
                continue;
            bool first_input = ids.empty() && first->role == ir::Role::user;
            std::size_t count = 1;
            // Visibility can exclude positions within a leaf. A cached run must
            // have exactly the same raw owner, extent and first-user region.
            while (cursor < context->messages.size() && count < contents->size() - where.index &&
                   context->messages[cursor].position == position + count &&
                   (scope == ProjectionScope::preserve ||
                    (*contents)[where.index + count].instruction_scope !=
                        ir::Scope::next_user_message)) {
                ++cursor;
                ++count;
            }
            std::optional<std::size_t> dynamic_offset;
            if (!dynamic_id.empty())
                for (std::size_t i = 0; i < count; ++i)
                    if ((*contents)[where.index + i].message_id == dynamic_id) {
                        dynamic_offset.emplace(i);
                        break;
                    }
            ActiveRun const* hit = nullptr;
            if (cache->runs) {
                auto const* old = &*cache->runs;
                auto match = [batch = where.batch, index = where.index, count, first_input,
                              dynamic_offset](ActiveRun const* run) {
                    return run->matches(batch, index, count, first_input, dynamic_offset);
                };
                if (runs.size() < old->size() && match(&(*old)[runs.size()]))
                    hit = std::addressof((*old)[runs.size()]);
                else {
                    auto found = read_range::first(old->begin(), old->end(), match);
                    if (found != old->end())
                        hit = std::addressof(*found);
                }
            }
            if (hit) {
                runs.push_back(*hit);
                runs.back().position = position;
            } else {
                std::vector<ir::Message> projected;
                ProjectionFacts local;
                projected.reserve(count);
                for (std::size_t i = 0; i < count; ++i) {
                    auto const* message = &((*contents)[where.index + i]);
                    auto region = message->role == ir::Role::user &&
                                          ((i == 0 && first_input) ||
                                           message->semantic_kind == "user_request" ||
                                           message->semantic_kind == "user_interjection")
                                      ? ir::Region::active_input
                                      : ir::Region::active_history;
                    if (dynamic_offset == i)
                        region = ir::Region::active_dynamic;
                    auto value = local.project(message, region, true, artifact_projection_);
                    if (std::holds_alternative<TableOutcome>(value))
                        return {{std::get<TableOutcome>(transfer::move(value))}};
                    projected.push_back(std::get<ir::Message>(transfer::move(value)));
                }
                auto sealed = ir::NativeValues::seal_messages(transfer::move(projected));
                if (std::holds_alternative<ir::Error>(sealed))
                    return {{table_error(std::get<ir::Error>(transfer::move(sealed)))}};
                runs.push_back({where.batch.identity(), position, where.index, count, first_input,
                                dynamic_offset, std::get<ir::MessageBatch>(transfer::move(sealed)),
                                transfer::move(local)});
            }
            auto const* run = &runs.back();
            facts.merge(&run->facts);
            for (auto m = run->projected->begin(); m != run->projected->end(); ++m)
                ids.push_back(m->message_id);
            auto range = runs.back().range();
            if (std::holds_alternative<ir::Error>(range))
                return {{table_error(std::get<ir::Error>(transfer::move(range)))}};
            slices.push_back(std::get<ir::MessageSlice>(transfer::move(range)));
        }
        auto sealed = ir::NativeValues::seal_active_input(transfer::move(slices));
        if (std::holds_alternative<ir::Error>(sealed))
            return {{table_error(std::get<ir::Error>(transfer::move(sealed)))}};
        auto* published = &record->projections[projection_index(scope)].emplace(
            ProjectionCache{record->token,
                            {},
                            transfer::move(ids),
                            transfer::move(facts),
                            std::get<ir::ActiveInput>(transfer::move(sealed)),
                            flux_foundry::make_lite_ptr<ActiveRuns const>(transfer::move(runs)),
                            std::string(dynamic_id)});
        return {{{}, table_id_, token, published->ids, {}, published->facts},
                *record->selected_raw,
                published->active};
    }
    [[nodiscard]] TableActiveProjection project_active(std::string_view id, TableNumber token) {
        return project_active(id, transfer::move(token), ProjectionScope::ordinary, {});
    }

    // The selected projection and compatibility pin are issued by the same
    // native record authority; no Python L1 view is required as evidence.
    static std::variant<bool, TableOutcome> select_record(Record const* record,
                                                          std::string_view input) {
        if (record->turn.state == TurnState::active)
            return false;
        if (input.empty())
            return true;
        auto field = record->turn.metadata.find("_pal_input_id");
        if (field == record->turn.metadata.end() || field->is_null())
            return true;
        if (!field->is_string())
            return TableOutcome{TableCode::unsupported,
                                "input identity requires compatibility normalization"};
        auto const* id = &field->get_ref<std::string const&>();
        auto ascii = [](std::string_view text) {
            return std::all_of(text.begin(), text.end(), [](unsigned char c) {
                return (c >= 0x20 && c < 0x7f) || (c >= 9 && c <= 13);
            });
        };
        if (!ascii(*id) || !ascii(input))
            return TableOutcome{TableCode::unsupported,
                                "input identity requires compatibility normalization"};
        auto begin = id->find_first_not_of(" \t\n\r\v\f");
        if (begin == id->npos)
            return true;
        return std::string_view(*id).substr(begin, id->find_last_not_of(" \t\n\r\v\f") - begin +
                                                       1) != input;
    }
    [[nodiscard]] std::optional<TableSelection>
    cached_selection(std::string_view input, TableNumber known, ProjectionScope scope) const {
        if (!on_owner())
            return TableSelection{{TableCode::wrong_owner, "foreign turn owner"}};
        auto const* cache = &*selections_[projection_index(scope)];
        if (known.value && known.value == cache->token && cache->epoch == settled_epoch_ &&
            cache->input == input)
            return TableSelection{{}, known, true, {}};
        return {};
    }
    [[nodiscard]] std::optional<TableSelection> cached_selection(std::string_view input,
                                                                 TableNumber known) const {
        return cached_selection(input, transfer::move(known), ProjectionScope::ordinary);
    }

    [[nodiscard]] std::optional<SelectedSeedFacts>
    selected_seed_facts(TableNumber token, ProjectionScope scope) const {
        if (!on_owner() || !token.value)
            return {};
        auto const* cache = &*selections_[projection_index(scope)];
        if (cache->token != token.value || cache->epoch != settled_epoch_)
            return {};
        auto const* identity = &cache->seed_identity;
        return SelectedSeedFacts{table_id_,
                                 token.value,
                                 identity->turn_id,
                                 identity->source_id,
                                 identity->token,
                                 cache->seed_selected,
                                 cache->seed_duplicate,
                                 cache->seed_head,
                                 cache->series && cache->series.size() ? cache->series.local(0)
                                                                       : ir::MessageBatch{}};
    }
    [[nodiscard]] TableSelection select_history(std::string_view input, ProjectionScope scope) {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        if (!next_selection_)
            return {{TableCode::exhausted, "selection identity exhausted"}};
        TableSelection result;
        result.records.reserve(current_->records.size());
        std::vector<ir::MessageBatch> selected_batches;
        selected_batches.reserve(current_->records.size());
        std::vector<TableSelectionPin> checklist_evidence;
        // Derive the seed placement facts once per settled selection, not
        // once per model round. The exact published summary is part of the
        // same owner observation as the selected series.
        const bool inspect_control = input.empty();
        std::vector<TurnKey> control_keys;
        control_keys.reserve(current_->records.size());
        auto summary = summary_identity();
        if (!summary.outcome)
            return {summary.outcome};
        auto identity = transfer::move(summary).value;
        std::string seed_id =
            identity.source_id.empty() ? std::string{} : "continuity:" + identity.source_id;
        bool seed_duplicate = false, seed_selected = false;
        std::optional<ir::MessageBatch> seed_head;
        std::optional<std::pair<std::size_t, std::size_t>> first_model_history,
            model_anchor_location;
        std::string model_anchor;
        bool model_anchor_ambiguous = false;
        if (!identity.source_id.empty()) {
            auto const* metadata = &current_->index.find(identity.turn_id)->second->turn.metadata;
            if (auto anchor = metadata->find("continuity_anchor");
                anchor != metadata->end() && anchor->is_string())
                model_anchor.assign(anchor->get<std::string>());
        }
        for (auto record = current_->records.begin(); record != current_->records.end(); ++record) {
            auto include = select_record(&*record, input);
            if (std::holds_alternative<TableOutcome>(include))
                return {std::get<TableOutcome>(transfer::move(include))};
            if (!std::get<bool>(include))
                continue;
            auto batch = project_settled(record->turn.id, {record->token}, scope);
            if (!batch.outcome)
                return {batch.outcome};
            auto facts = view_context(record->turn.id, {record->token}, true);
            if (!facts.outcome)
                return {facts.outcome};
            if (record->selected_token != record->token || !record->selected_raw ||
                !record->selected_raw->value || !record->selected_raw->checklist) {
                record->selected_raw.emplace(TableSelectionPin{
                    flux_foundry::make_lite_ptr<Turn const>(record->turn), ThreadAffinity{},
                    flux_foundry::make_lite_ptr<std::vector<std::size_t> const>(
                        prompt_context::checklist_positions(&facts.facts))});
                record->selected_token = record->token;
            }
            if (batch.ids.size() > std::numeric_limits<std::size_t>::max() - result.message_count)
                return {{TableCode::limit, "selected series extent overflow"}};
            result.message_count += batch.ids.size();
            if (!seed_head && !batch.ids.empty())
                seed_head.emplace(batch.messages);
            if (!seed_id.empty() && !first_model_history)
                for (std::size_t i = 0; i < batch.messages->size(); ++i) {
                    auto role = (*batch.messages.get())[i].role;
                    if (role != ir::Role::system && role != ir::Role::developer) {
                        first_model_history.emplace(std::pair{selected_batches.size(), i});
                        break;
                    }
                }
            seed_selected |= record->turn.id == identity.turn_id && record->token == identity.token;
            if (!seed_id.empty() && !seed_duplicate)
                seed_duplicate =
                    std::find(batch.ids.begin(), batch.ids.end(), seed_id) != batch.ids.end();
            if (!model_anchor.empty())
                for (std::size_t i = 0; i < batch.ids.size(); ++i)
                    if (batch.ids[i] == model_anchor) {
                        if (model_anchor_location)
                            model_anchor_ambiguous = true;
                        else
                            model_anchor_location.emplace(std::pair{selected_batches.size(), i});
                    }
            selected_batches.push_back(batch.messages);
            auto const* f = &batch.facts;
            result.summary.image |= f->image;
            result.summary.native_window |= f->native_window;
            result.summary.unbound_reasoning |= f->unbound_reasoning;
            result.summary.effort_update |= f->effort_update;
            result.summary.scoped_instruction |= f->scoped_instruction;
            result.summary.control_exact &= f->control_exact;
            result.summary.control_handoff |= f->control_handoff;
            result.summary.control_unbound_opaque |= f->control_unbound_opaque;
            result.summary.replay_bindings.insert(f->replay_bindings.begin(),
                                                  f->replay_bindings.end());
            // Retain only the indexed evidence used by checklist projection.
            // The actual message bodies stay in their existing immutable pins.
            if (scope == ProjectionScope::ordinary && !record->selected_raw->checklist->empty())
                checklist_evidence.push_back(*record->selected_raw);
            control_keys.push_back({record->turn.id, record->token});
            result.records.push_back({record->turn.id, transfer::move(batch), transfer::move(facts),
                                      *record->selected_raw});
        }
        auto sealed = ir::BatchSeries::seal(transfer::move(selected_batches));
        if (!sealed)
            return {{TableCode::schema, "missing selected series batch"}};
        auto series = *transfer::move(sealed);
        const auto ticket = next_selection_++;
        selections_[projection_index(scope)].emplace(
            SelectionCache{.epoch = settled_epoch_,
                           .token = ticket,
                           .input = std::string(input),
                           .record_count = result.records.size(),
                           .control_exact = result.summary.control_exact,
                           .control_handoff = result.summary.control_handoff,
                           .control_unbound = result.summary.control_unbound_opaque,
                           .seed_duplicate = seed_duplicate,
                           .series = series,
                           .checklist_evidence = transfer::move(checklist_evidence),
                           .seed_head = seed_head.value_or(ir::MessageBatch{}),
                           .first_model_history = first_model_history,
                           .model_anchor = transfer::move(model_anchor),
                           .model_anchor_location = model_anchor_location,
                           .model_anchor_ambiguous = model_anchor_ambiguous,
                           .seed_identity = transfer::move(identity),
                           .seed_selected = seed_selected,
                           .control_facts = inspect_control ? result.summary : ProjectionFacts{},
                           .control_keys = transfer::move(control_keys),
                           .control_count = inspect_control ? result.message_count : 0});
        return {{},
                {ticket},
                false,
                std::exchange(result.records, {}),
                transfer::move(series),
                std::exchange(result.summary, {}),
                result.message_count};
    }
    [[nodiscard]] TableSelection select_history(std::string_view input) {
        return select_history(input, ProjectionScope::ordinary);
    }

    [[nodiscard]] std::variant<std::vector<TableSelectionPin>, TableOutcome>
    ordinary_checklist_evidence() {
        if (!on_owner())
            return TableOutcome{TableCode::wrong_owner, "foreign turn owner"};
        auto const* cache = &*selections_[projection_index(ProjectionScope::ordinary)];
        if (!cache->token || cache->epoch != settled_epoch_ || !cache->input.empty() ||
            !cache->series) {
            auto selected = select_history("", ProjectionScope::ordinary);
            if (!selected.outcome)
                return selected.outcome;
        }
        return cache->checklist_evidence;
    }
    // The stable preamble is obtained from the active record's committed
    // epoch, never reconstructed from a caller's request description.
    [[nodiscard]] TableModelProjection model_projection(std::string_view input, std::string_view id,
                                                        TableNumber token) {
        return model_projection(input, id, token, ProjectionScope::ordinary, {});
    }
    [[nodiscard]] TableModelProjection model_projection(std::string_view input, std::string_view id,
                                                        TableNumber token, ProjectionScope scope,
                                                        std::string_view dynamic_id) {
        auto projected = project_active(id, token, scope, dynamic_id);
        if (!projected.batch.outcome)
            return {projected.batch.outcome};
        if (!projected.active)
            return {{TableCode::schema, "missing native active projection"}};
        auto const* record = &*current_->index.find(id)->second;
        std::vector<ir::MessageBatch> leading;
        if (!record->preamble_epoch.empty()) {
            auto pinned = current_->preambles.find(record->preamble_epoch);
            if (pinned == current_->preambles.end() || !pinned->second.value->wire)
                return {{TableCode::schema, "missing committed prompt epoch"}};
            leading.push_back(pinned->second.value->wire);
        }
        auto const* cache = &*selections_[projection_index(scope)];
        bool reused = cache->token && cache->epoch == settled_epoch_ && cache->input == input &&
                      bool(cache->series);
        if (!reused) {
            auto selected = select_history(input, scope);
            if (!selected.outcome)
                return {selected.outcome};
        }
        if (!cache->series)
            return {{TableCode::schema, "missing settled projection"}};
        return {{},
                table_id_,
                {cache->token},
                token,
                reused,
                ir::StableBatchList(transfer::move(leading), cache->series),
                transfer::move(projected).active};
    }
    // Place the existing standalone continuity seal in the exact detached
    // model view. Only the cold settled selection may re-seal one affected
    // L batch; every warm R-only capture keeps that series identity.
    [[nodiscard]] TableModelProjection place_model_standalone_seed(TableModelProjection projected,
                                                                   ProjectionScope scope,
                                                                   ir::MessageBatch seed) {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        if (!projected.outcome)
            return projected;
        auto* cache = &*selections_[projection_index(scope)];
        if (projected.table != table_id_ || !projected.selection.value ||
            projected.selection.value != cache->token || cache->epoch != settled_epoch_ ||
            !cache->series || !projected.stable.matches_series(cache->series) || !projected.right)
            return {{TableCode::stale, "model continuity selection changed"}};
        auto summary = summary_identity();
        if (!summary.outcome)
            return {summary.outcome};
        auto const* identity = &summary.value;
        if (!seed || seed->size() != 1 || identity->source_id.empty() ||
            seed->front().message_id != "continuity:" + identity->source_id)
            return {{TableCode::invalid, "invalid model continuity seal"}};
        if (!cache->seed_selected || cache->seed_identity.turn_id != identity->turn_id ||
            cache->seed_identity.source_id != identity->source_id ||
            cache->seed_identity.token != identity->token)
            return {{TableCode::stale, "model continuity source changed"}};
        if (cache->seed_duplicate)
            return {{TableCode::unsupported, "duplicate settled model continuity"}};
        auto header = [](auto role) {
            return role == ir::Role::system || role == ir::Role::developer;
        };
        std::size_t active_headers = 0;
        bool active_history = false;
        // R is independently sealed and may change every round. No settled
        // range is inspected here; the first L history coordinate is cached.
        for (auto slice : projected.right->slices())
            for (auto message : slice.messages()) {

                if (message.message_id == seed->front().message_id)
                    return {{TableCode::unsupported, "duplicate active model continuity"}};
                if (!active_history && header(message.role))
                    ++active_headers;
                else
                    active_history = true;
            }
        if (!cache->first_model_history && active_headers) {
            auto placed = ir::NativeValues::splice_input(projected.right.pin(), active_headers,
                                                         transfer::move(seed));
            if (std::holds_alternative<ir::Error>(placed))
                return {table_error(std::get<ir::Error>(transfer::move(placed)))};
            auto active = ir::NativeValues::as_active_input(
                std::get<ir::FrozenInput>(transfer::move(placed)));
            if (std::holds_alternative<ir::Error>(active))
                return {table_error(std::get<ir::Error>(transfer::move(active)))};
            return {projected.outcome,
                    projected.table,
                    projected.selection,
                    projected.active,
                    projected.reused_settled,
                    transfer::move(projected).stable,
                    std::get<ir::ActiveInput>(transfer::move(active))};
        }
        if (!cache->seed_head || !header(cache->seed_head->front().role)) {
            projected.stable.append_leading(transfer::move(seed));
            return projected;
        }
        if (!cache->placed || cache->placed->seed != seed || !cache->placed->anchor.empty()) {
            if (cache->series.size() == std::numeric_limits<std::size_t>::max())
                return {{TableCode::limit, "model continuity series extent overflow"}};
            auto location = cache->first_model_history.value_or(
                std::pair{cache->series.size(), std::size_t{0}});
            std::vector<ir::MessageBatch> batches;
            batches.reserve(cache->series.size() + 1);
            for (std::size_t i = 0; i < cache->series.size(); ++i) {
                auto batch = cache->series.local(i);
                if (i == location.first) {
                    if (!location.second)
                        batches.push_back(seed);
                    else {
                        if (location.second >= batch->size())
                            return {{TableCode::schema, "invalid model continuity location"}};
                        std::vector<ir::Message> messages;
                        messages.reserve(batch->size() + 1);
                        for (std::size_t j = 0; j < batch->size(); ++j) {
                            if (j == location.second)
                                messages.push_back(seed->front());
                            messages.push_back((*batch.get())[j]);
                        }
                        auto merged = ir::NativeValues::seal_messages(transfer::move(messages));
                        if (std::holds_alternative<ir::Error>(merged))
                            return {table_error(std::get<ir::Error>(transfer::move(merged)))};
                        batches.push_back(std::get<ir::MessageBatch>(transfer::move(merged)));
                        continue;
                    }
                }
                batches.push_back(transfer::move(batch));
            }
            if (location.first == cache->series.size())
                batches.push_back(seed);
            auto sealed = ir::BatchSeries::seal(transfer::move(batches));
            if (!sealed)
                return {{TableCode::schema, "missing placed model continuity batch"}};
            cache->placed.emplace(
                SelectionCache::Placement{transfer::move(seed), *transfer::move(sealed), {}});
        }
        if (!projected.stable.replace_series(cache->series, cache->placed->series))
            return {{TableCode::stale, "model continuity series changed"}};
        return projected;
    }
    // Exact legacy text attachment to a selected durable user. Unaffected
    // L/R pins retain their ownership; only one wire message changes.
    [[nodiscard]] TableModelProjection
    place_model_anchored_seed(TableModelProjection projected, ProjectionScope scope,
                              std::string active_id, std::string anchor, ir::MessageBatch seed) {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        if (!projected.outcome)
            return projected;
        auto* cache = &*selections_[projection_index(scope)];
        if (projected.table != table_id_ || !projected.selection.value ||
            projected.selection.value != cache->token || cache->epoch != settled_epoch_ ||
            !cache->series || !projected.stable.matches_series(cache->series) || !projected.right)
            return {{TableCode::stale, "anchored model selection changed"}};
        auto summary = summary_identity();
        if (!summary.outcome)
            return {summary.outcome};
        auto const* identity = &summary.value;
        if (anchor.empty() || !seed || seed->size() != 1 || identity->source_id.empty() ||
            seed->front().parts.size() != 1 ||
            !std::holds_alternative<ir::Text>(seed->front().parts.front()) ||
            seed->front().message_id != "continuity:" + identity->source_id)
            return {{TableCode::invalid, "invalid anchored continuity seal"}};
        if (!cache->seed_selected || cache->seed_identity.turn_id != identity->turn_id ||
            cache->seed_identity.source_id != identity->source_id ||
            cache->seed_identity.token != identity->token || cache->model_anchor != anchor)
            return {{TableCode::stale, "anchored model source changed"}};
        if (cache->seed_duplicate || cache->model_anchor_ambiguous)
            return {{TableCode::unsupported, "ambiguous settled model continuity"}};
        std::optional<std::pair<std::size_t, ir::Region>> active_location;
        std::size_t position = 0;
        for (auto slice : projected.right->slices())
            for (auto message : slice.messages()) {

                if (message.message_id == seed->front().message_id)
                    return {{TableCode::unsupported, "duplicate active model continuity"}};
                if (message.message_id == anchor) {
                    if (active_location || cache->model_anchor_location)
                        return {{TableCode::unsupported, "ambiguous active model anchor"}};
                    active_location.emplace(std::pair{position, message.prompt_region});
                }
                ++position;
            }
        if (!cache->model_anchor_location && !active_location)
            return place_model_standalone_seed(transfer::move(projected), scope,
                                               transfer::move(seed));

        using Adjusted = std::variant<std::optional<ir::Message>, TableOutcome>;
        auto attach = [this, source_id = identity->source_id, anchor = std::string_view(anchor),
                       seed](TurnKey key, ir::Region region, bool active) -> Adjusted {
            auto found = current_->index.find(key.id);
            if (found == current_->index.end() || found->second->token != key.token ||
                (found->second->turn.state == TurnState::active) != active)
                return TableOutcome{TableCode::stale, "continuity anchor record changed"};
            auto const* record = &*found->second;
            std::optional<ir::Message> raw;
            for (std::size_t i = 0; i < visible_extent(record); ++i) {
                auto const* message = visible_at(record, i);
                if (message->message_id == anchor) {
                    if (raw)
                        return TableOutcome{TableCode::unsupported, "ambiguous raw model anchor"};
                    raw.emplace(*message);
                }
            }
            if (!raw || raw->role != ir::Role::user || raw->replay ||
                raw->semantic_kind == "pal_prompt_context" ||
                raw->semantic_kind == "runtime_context_summary")
                return TableOutcome{TableCode::unsupported,
                                    "model continuity requires a durable user anchor"};
            auto* prior = std::get_if<std::string>(&raw->owner.conversation.continuity_id);
            if (prior && *prior == source_id)
                return std::optional<ir::Message>{};
            if (raw->owner.conversation.continuity_id.index() != 0)
                return TableOutcome{TableCode::unsupported, "foreign model continuity anchor"};
            raw->parts.insert(raw->parts.begin(), seed->front().parts.front());
            raw->owner.conversation.continuity_id.emplace<std::string>(source_id);
            raw->owner.legacy_continuity_record.reset();
            raw->controls.cache_boundary = ir::CacheBoundary::continuity_start;
            ProjectionFacts facts;
            auto wire = facts.project(&*raw, region, active, artifact_projection_);
            if (std::holds_alternative<TableOutcome>(wire))
                return std::get<TableOutcome>(transfer::move(wire));
            return std::optional<ir::Message>{std::get<ir::Message>(transfer::move(wire))};
        };
        if (cache->model_anchor_location) {
            auto [batch_index, within] = *cache->model_anchor_location;
            if (batch_index >= cache->series.size() || batch_index >= cache->control_keys.size() ||
                within >= cache->series.local(batch_index)->size())
                return {{TableCode::schema, "invalid selected model anchor coordinate"}};
            if (!cache->placed || cache->placed->seed != seed || cache->placed->anchor != anchor) {
                auto adjusted =
                    attach(cache->control_keys[batch_index], ir::Region::settled_history, false);
                if (std::holds_alternative<TableOutcome>(adjusted))
                    return {std::get<TableOutcome>(transfer::move(adjusted))};
                auto message = std::get<std::optional<ir::Message>>(transfer::move(adjusted));
                if (!message)
                    return projected;
                auto original = cache->series.local(batch_index);
                std::vector<ir::Message> messages;
                messages.reserve(original->size());
                for (std::size_t i = 0; i < within; ++i)
                    messages.push_back((*original.get())[i]);
                messages.push_back(*transfer::move(message));
                for (std::size_t i = within + 1; i < original->size(); ++i)
                    messages.push_back((*original.get())[i]);
                auto sealed = ir::NativeValues::seal_messages(transfer::move(messages));
                if (std::holds_alternative<ir::Error>(sealed))
                    return {table_error(std::get<ir::Error>(transfer::move(sealed)))};
                auto changed = std::get<ir::MessageBatch>(transfer::move(sealed));
                std::vector<ir::MessageBatch> batches;
                batches.reserve(cache->series.size());
                for (std::size_t i = 0; i < cache->series.size(); ++i)
                    batches.push_back(i == batch_index ? changed : cache->series.local(i));
                auto series = ir::BatchSeries::seal(transfer::move(batches));
                if (!series)
                    return {{TableCode::schema, "missing anchored model series"}};
                cache->placed.emplace(SelectionCache::Placement{
                    transfer::move(seed), *transfer::move(series), transfer::move(anchor)});
            }
            if (!projected.stable.replace_series(cache->series, cache->placed->series))
                return {{TableCode::stale, "anchored model series changed"}};
            return projected;
        }
        auto [at, region] = *active_location;
        if (at >= projected.right->count)
            return {{TableCode::schema, "invalid active model anchor coordinate"}};
        auto adjusted = attach({transfer::move(active_id), projected.active.value}, region, true);
        if (std::holds_alternative<TableOutcome>(adjusted))
            return {std::get<TableOutcome>(transfer::move(adjusted))};
        auto message = std::get<std::optional<ir::Message>>(transfer::move(adjusted));
        if (!message)
            return projected;
        auto sealed = ir::NativeValues::seal_messages({*transfer::move(message)});
        if (std::holds_alternative<ir::Error>(sealed))
            return {table_error(std::get<ir::Error>(transfer::move(sealed)))};
        std::vector<ir::InputRange> ranges;
        if (at)
            ranges.push_back({projected.right.pin(), 0, at, {}});
        ranges.push_back({std::get<ir::MessageBatch>(transfer::move(sealed)), 0, 1, {}});
        auto remaining = projected.right->count - at - 1;
        if (remaining)
            ranges.push_back({projected.right.pin(), at + 1, remaining, {}});
        auto composed = ir::NativeValues::compose_input(transfer::move(ranges));
        if (std::holds_alternative<ir::Error>(composed))
            return {table_error(std::get<ir::Error>(transfer::move(composed)))};
        auto active =
            ir::NativeValues::as_active_input(std::get<ir::FrozenInput>(transfer::move(composed)));
        if (std::holds_alternative<ir::Error>(active))
            return {table_error(std::get<ir::Error>(transfer::move(active)))};
        return {projected.outcome,
                projected.table,
                projected.selection,
                projected.active,
                projected.reused_settled,
                transfer::move(projected).stable,
                std::get<ir::ActiveInput>(transfer::move(active))};
    }
    [[nodiscard]] TableOutcome validate_model_projection(std::uint64_t table, TableNumber selection,
                                                         std::string_view input,
                                                         std::string_view id, TableNumber active,
                                                         ProjectionScope scope) const {
        if (!on_owner())
            return {TableCode::wrong_owner, "foreign turn owner"};
        if (!table || table != table_id_)
            return {TableCode::stale, "foreign prompt table"};
        auto key = lookup(id);
        if (!key.outcome)
            return key.outcome;
        if (!active.value || key.token.value != active.value ||
            current_->index.find(id)->second->turn.state != TurnState::active)
            return {TableCode::stale, "active prompt record changed"};
        auto const* cache = &*selections_[projection_index(scope)];
        if (!selection.value || cache->token != selection.value || cache->epoch != settled_epoch_ ||
            cache->input != input || !cache->series)
            return {TableCode::stale, "settled prompt selection changed"};
        return {};
    }
    // Human model-switch advice is an idle read of the complete semantic
    // history. Keep scoped instructions rather than mistaking their ordinary
    // projection omission for provider incompatibility. No generation pin
    // or active record is created by this capture.
    // A side owner borrows the ordinary closed selection even if the main
    // record is active. The immutable series outlives later main publication.
    [[nodiscard]] TableIdleProjection borrow_closed_model_projection() {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        auto const* cache = &*selections_[projection_index(ProjectionScope::ordinary)];
        if (!cache->token || cache->epoch != settled_epoch_ || !cache->input.empty() ||
            !cache->series) {
            auto selected = select_history("", ProjectionScope::ordinary);
            if (!selected.outcome)
                return {selected.outcome};
        }
        if (!cache->series)
            return {{TableCode::schema, "missing borrowed history projection"}};
        return {{}, {cache->token}, cache->series, cache->control_handoff, cache->control_unbound};
    }
    [[nodiscard]] TableIdleProjection idle_model_projection(ProjectionScope scope) {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        auto const* cache = &*selections_[projection_index(scope)];
        if (!cache->token || cache->epoch != settled_epoch_ || !cache->input.empty() ||
            !cache->series) {
            auto selected = select_history("", scope);
            if (!selected.outcome)
                return {selected.outcome};
        }
        if (cache->record_count != current_->records.size())
            return {{TableCode::stale, "idle model advice requires closed history"}};
        if (!cache->series)
            return {{TableCode::schema, "missing idle history projection"}};
        return {{}, {cache->token}, cache->series, cache->control_handoff, cache->control_unbound};
    }
    [[nodiscard]] TableIdleProjection idle_model_projection() {
        return idle_model_projection(ProjectionScope::preserve);
    }

    [[nodiscard]] TableControlSelection control_selection(TableNumber token,
                                                          ProjectionScope scope) const noexcept {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        auto const* cache = &*selections_[projection_index(scope)];
        if (!token.value || token.value != cache->token || cache->epoch != settled_epoch_ ||
            !cache->input.empty())
            return {{TableCode::stale, "control history selection changed"}};
        if (!cache->control_exact || cache->record_count != current_->records.size())
            return {{TableCode::unsupported, "control history differs from settled projection"}};
        return {{}, cache->control_handoff, cache->control_unbound};
    }
    [[nodiscard]] TableControlSelection control_selection(TableNumber token) const noexcept {
        return control_selection(transfer::move(token), ProjectionScope::ordinary);
    }

    // Preserve the canonical standalone seal on the common path. A
    // legacy anchored or leading-header placement adjusts only one batch
    // on a cold selection and retains that detached series for warm advice.
    // Neither path publishes a cut, summary anchor or history change.
    enum class ClosedContinuityView { idle_control, borrowed_ordinary };
    template <class Project>
    [[nodiscard]] TableControlProjection
    closed_continuity_projection(TableNumber token, SubmissionPosition cut,
                                 ClosedContinuityView view, Project project) {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        auto scope = view == ClosedContinuityView::idle_control ? ProjectionScope::preserve
                                                                : ProjectionScope::ordinary;
        auto* cache = &*selections_[projection_index(scope)];
        auto control =
            view == ClosedContinuityView::idle_control
                ? control_selection(token, scope)
                : TableControlSelection{{}, cache->control_handoff, cache->control_unbound};
        if (!control.outcome)
            return {control.outcome};
        if (!token.value || token.value != cache->token || cache->epoch != settled_epoch_ ||
            !cache->input.empty() || !cache->series ||
            cache->series.size() != cache->record_count ||
            cache->control_keys.size() != cache->record_count)
            return {{TableCode::stale, "closed continuity selection changed"}};
        auto summary = summary_identity();
        if (!summary.outcome)
            return {summary.outcome};
        auto* identity = &summary.value;
        if (identity->source_id.empty())
            return {{}, control.handoff, control.unbound_opaque};
        // The borrowed view must not consume an active or foreign summary.
        // Revalidate even a cached adjustment before reusing its immutable pin.
        if (!cache->seed_selected || cache->seed_identity.turn_id != identity->turn_id ||
            cache->seed_identity.source_id != identity->source_id ||
            cache->seed_identity.token != identity->token)
            return {{TableCode::stale, "summary is not in the selected closed history"}};
        if (cache->control_adjustment && cache->control_cut == cut)
            return *cache->control_adjustment;
        if (cache->seed_duplicate)
            return {{TableCode::unsupported, "duplicate continuity in control projection"}};
        auto const* record = &*current_->index.find(identity->turn_id)->second;
        if (identity->position >= record->turn.messages->size())
            return {{TableCode::schema, "missing control continuity source"}};
        auto const* source = (*record->turn.messages)[identity->position];
        bool opaque = source->replay && source->replay->payload.contains("_pal_compaction");
        bool standalone = opaque;
        if (!opaque) {
            if (cut.whole > current_->records.size())
                return {{TableCode::invalid, "control cut outside history"}};
            auto included = prefix_contains_turn(identity->turn_id, cut);
            if (!included.outcome)
                return {included.outcome};
            standalone = included.seen;
        }
        if (!cache->series || !cache->series.size() || cache->series.size() != cache->record_count)
            return {{TableCode::schema, "missing control selection head"}};
        auto head = cache->seed_head ? cache->seed_head : cache->series.local(0);
        auto header = [](ir::Role role) {
            return role == ir::Role::system || role == ir::Role::developer;
        };
        if (standalone && identity->position == 0 && record->turn.messages->size() == 1 &&
            (head->empty() || !header(head->front().role))) {
            ProjectionHead projected_head(transfer::move(head));
            auto seed =
                project_request_seed(identity->turn_id, {identity->token},
                                     transfer::move(projected_head), transfer::move(project));
            if (!seed.wire.outcome)
                return {seed.wire.outcome};
            if (!seed.raw || !seed.wire.messages || seed.wire.ids.size() != 1)
                return {{TableCode::schema, "invalid control continuity receipt"}};
            return {{},
                    control.handoff || seed.wire.facts.native_window,
                    control.unbound_opaque,
                    transfer::move(seed)};
        }
        auto projected = project(source);
        if (std::holds_alternative<TableOutcome>(projected))
            return {std::get<TableOutcome>(transfer::move(projected))};
        std::optional<ir::Message> adjusted(std::get<ir::Message>(transfer::move(projected)));
        std::string anchor;
        if (!standalone) {
            if (auto found = record->turn.metadata.find("continuity_anchor");
                found != record->turn.metadata.end() && !found->is_null()) {
                if (!found->is_string())
                    return {{TableCode::unsupported, "noncanonical control continuity anchor"}};
                anchor.assign(found->get<std::string>());
            }
        }
        // The legacy missing-anchor choice is computed against the immutable
        // visible history. It is not persisted by this read-only query.
        struct Location {
            std::size_t batch, message, offset;
        };
        std::optional<Location> first_history, first_user, explicit_anchor;
        std::size_t offset = 0;
        for (std::size_t i = 0; i < cache->series.size(); ++i) {
            auto batch = cache->series.local(i);
            for (std::size_t j = 0; j < batch->size(); ++j, ++offset) {
                auto const* value = &(*batch.get())[j];
                if (!first_history && !header(value->role))
                    first_history.emplace(Location{i, j, offset});
                if (!first_user && value->role == ir::Role::user &&
                    value->semantic_kind != "pal_prompt_context" &&
                    value->semantic_kind != "runtime_context_summary")
                    first_user.emplace(Location{i, j, offset});
                if (!anchor.empty() && value->message_id == anchor) {
                    if (explicit_anchor)
                        return {{TableCode::unsupported, "ambiguous control continuity anchor"}};
                    explicit_anchor.emplace(Location{i, j, offset});
                }
            }
        }
        if (offset != cache->control_count)
            return {{TableCode::schema, "control selection extent changed"}};
        auto target = standalone       ? std::optional<Location>{}
                      : anchor.empty() ? first_user
                                       : explicit_anchor;
        bool inserted = !target;
        auto location =
            target ? *target
                   : first_history.value_or(
                         Location{cache->series.size() - 1,
                                  cache->series.local(cache->series.size() - 1)->size(), offset});
        auto const* key = &cache->control_keys[location.batch];
        auto found = current_->index.find(key->id);
        if (found == current_->index.end() || found->second->token != key->token)
            return {{TableCode::stale, "adjusted closed record changed"}};
        auto actual = found->second;
        auto original = project_settled(key->id, {key->token}, scope);
        if (!original.outcome)
            return {original.outcome};
        if (original.messages != cache->series.local(location.batch))
            return {{TableCode::stale, "adjusted control batch changed"}};
        if (!inserted) {
            auto const* selected = &(*original.messages.get())[location.message];
            std::optional<ir::Message> raw;
            for (auto value : *actual->turn.messages)
                if (value->message_id == selected->message_id) {
                    if (raw)
                        return {
                            {TableCode::unsupported, "ambiguous raw control continuity anchor"}};
                    raw.emplace(*value);
                }
            if (!raw || raw->role != ir::Role::user || raw->replay ||
                raw->semantic_kind == "pal_prompt_context" ||
                raw->semantic_kind == "runtime_context_summary" || adjusted->parts.size() != 1)
                return {{TableCode::unsupported, "control continuity requires a user anchor"}};
            auto* prior = std::get_if<std::string>(&raw->owner.conversation.continuity_id);
            if (prior && *prior == identity->source_id) {
                cache->control_cut.emplace(cut);
                cache->control_adjustment.emplace(
                    TableControlProjection{{}, control.handoff, control.unbound_opaque});
                return *cache->control_adjustment;
            }
            if (raw->owner.conversation.continuity_id.index() != 0)
                return {{TableCode::unsupported, "foreign control continuity anchor"}};
            raw->parts.insert(raw->parts.begin(), std::exchange(adjusted->parts.front(), {}));
            raw->owner.conversation.continuity_id.emplace<std::string>(identity->source_id);
            raw->owner.legacy_continuity_record.reset();
            raw->controls.cache_boundary = ir::CacheBoundary::continuity_start;
            raw->prompt_region = ir::Region::settled_history;
            adjusted.emplace(*transfer::move(raw));
        }
        ProjectionFacts added;
        auto wire =
            added.project(&*adjusted, ir::Region::settled_history, false, artifact_projection_);
        if (std::holds_alternative<TableOutcome>(wire))
            return {std::get<TableOutcome>(transfer::move(wire))};
        auto raw_pin = ir::NativeValues::seal_messages({*transfer::move(adjusted)});
        if (std::holds_alternative<ir::Error>(raw_pin))
            return {table_error(std::get<ir::Error>(transfer::move(raw_pin)))};
        auto raw = std::get<ir::MessageBatch>(transfer::move(raw_pin));
        // Only the touched batch is re-sealed. The series retains every
        // other batch's original owner and provider-facing bytes.
        std::vector<ir::Message> messages;
        messages.reserve(original.messages->size() + static_cast<std::size_t>(inserted));
        for (std::size_t i = 0; i < location.message; ++i)
            messages.push_back((*original.messages.get())[i]);
        messages.push_back(std::get<ir::Message>(transfer::move(wire)));
        if (inserted)
            original.ids.insert(original.ids.begin() +
                                    static_cast<std::ptrdiff_t>(location.message),
                                raw->front().message_id);
        for (auto i = location.message + static_cast<std::size_t>(!inserted);
             i < original.messages->size(); ++i)
            messages.push_back((*original.messages.get())[i]);
        auto sealed = ir::NativeValues::seal_messages(transfer::move(messages));
        if (std::holds_alternative<ir::Error>(sealed))
            return {table_error(std::get<ir::Error>(transfer::move(sealed)))};
        auto replacement = std::get<ir::MessageBatch>(transfer::move(sealed));
        original.facts.merge(&added);
        std::vector<ir::MessageBatch> batches;
        batches.reserve(cache->series.size());
        for (std::size_t i = 0; i < cache->series.size(); ++i)
            batches.push_back(i == location.batch ? replacement : cache->series.local(i));
        auto series = ir::BatchSeries::seal(transfer::move(batches));
        if (!series || (inserted && offset == std::numeric_limits<std::size_t>::max()))
            return {{TableCode::limit, "control adjustment extent overflow"}};
        auto facts = cache->control_facts;
        facts.merge(&added);
        TableControlAdjustment adjustment{
            location.batch,
            location.offset,
            inserted,
            TableProjectionBatch{original.outcome, original.table, original.token,
                                 std::exchange(original.ids, {}), transfer::move(replacement),
                                 std::exchange(original.facts, {})},
            transfer::move(raw),
            *transfer::move(series),
            transfer::move(facts),
            offset + static_cast<std::size_t>(inserted)};
        cache->control_cut.emplace(cut);
        cache->control_adjustment.emplace(
            TableControlProjection{{},
                                   control.handoff || added.native_window,
                                   control.unbound_opaque,
                                   {},
                                   transfer::move(adjustment)});
        return *cache->control_adjustment;
    }
    template <class Project>
    [[nodiscard]] TableControlProjection
    control_projection(TableNumber token, SubmissionPosition cut, Project project) {
        return closed_continuity_projection(token, cut, ClosedContinuityView::idle_control,
                                            transfer::move(project));
    }
    [[nodiscard]] TablePosition promotable(SubmissionPosition start, bool include_active) const {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        if (start.whole >= current_->records.size())
            return {{}, start};
        auto index = start.whole;
        auto it = position_at(index);
        if (start.intra && it->turn.state == TurnState::active) {
            return {
                {},
                {index, include_active ? closed_response_prefix(&*it, start.intra) : start.intra}};
        }
        // A previously partial but now closed boundary becomes wholly L.
        for (; it != current_->records.end(); ++it, ++index) {
            if (it->turn.state == TurnState::active)
                return {{}, {index, include_active ? closed_response_prefix(&*it, 0) : 0}};
        }
        return {{}, {index, 0}};
    }
    [[nodiscard]] TableSubmissionCandidates submission_candidates(SubmissionPosition start) const {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        if (start.whole > current_->records.size() ||
            (start.whole == current_->records.size() && start.intra))
            return {{TableCode::invalid, "submission start outside history"}};
        TableSubmissionCandidates result{{}, {epoch_}, {}};
        auto index = start.whole;
        for (auto it = position_at(index); it != current_->records.end(); ++it, ++index) {
            auto begin = index == start.whole ? start.intra : 0;
            auto extent = visible_extent(&*it);
            if (begin > extent)
                return {{TableCode::invalid, "submission start outside turn"}};
            auto limit = complete_extent(&*it);
            if (limit < begin) {
                limit = begin;
                while (limit < extent && visible_at(&*it, limit)->state == ir::State::complete)
                    ++limit;
            }
            for (auto n = begin; n < limit; ++n)
                result.ids.push_back(visible_at(&*it, n)->message_id);
            if (limit < extent || it->turn.state == TurnState::active)
                break;
        }
        return result;
    }
    [[nodiscard]] TableSubmission prepare_submission(SubmissionFence fence, SubmissionIds available,
                                                     std::optional<std::uint64_t> expected) const {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        if (!table_id_)
            return {{TableCode::exhausted, "turn table identity exhausted"}};
        if (expected && *expected != epoch_)
            return {{TableCode::stale, "submission candidate extent changed"}};
        auto start = fence.position;
        if (start.whole > current_->records.size() ||
            (start.whole == current_->records.size() && start.intra))
            return {{TableCode::invalid, "submission start outside history"}};
        SubmissionProof proof{table_id_, transfer::move(fence), start};
        auto index = start.whole;
        for (auto it = position_at(start.whole); it != current_->records.end(); ++it, ++index) {
            auto const* record = &*it;
            auto begin = index == start.whole ? start.intra : 0;
            auto extent = visible_extent(record);
            if (begin > extent)
                return {{TableCode::invalid, "submission start outside turn"}};
            auto limit = begin;
            for (auto n = begin; n < extent; ++n) {
                auto const* message = visible_at(record, n);
                if (!submission_detail::admitted(message, &available))
                    break;
                if (closed_at(record, n + 1))
                    limit = n + 1;
            }
            if (limit > begin) {
                for (auto n = begin; n < limit; ++n) {
                    auto const* id = &visible_at(record, n)->message_id;
                    if (available.values.contains(*id))
                        proof.required.values.insert(*id);
                }
                proof.spans.push_back(pin_span(record, begin, limit));
                proof.count += limit - begin;
            }
            if (limit == extent && record->turn.state != TurnState::active)
                proof.target.advance(index + 1, 0);
            else {
                proof.target.advance(index, limit);
                break;
            }
        }
        return {
            {},
            {flux_foundry::make_lite_ptr<SubmissionProof const>(transfer::move(proof)), owner_}};
    }
    [[nodiscard]] TableSubmission prepare_submission(SubmissionFence fence,
                                                     SubmissionIds available) const {
        return prepare_submission(transfer::move(fence), transfer::move(available), {});
    }

    [[nodiscard]] TableSuccess validate_submission(SubmissionPin pin, SubmissionFence fence,
                                                   SubmissionPosition target,
                                                   SubmissionIds accepted) const {
        if (!on_owner() || pin.owner != owner_)
            return {{TableCode::wrong_owner, "foreign submission owner"}};
        if (!pin.value || pin.value->table != table_id_ || pin.value->fence != fence ||
            pin.value->target != target || !pin.value->count)
            return {{}, false};
        auto const* proof = &*pin.value;
        auto start = fence.position;
        if (target <= start || target.whole > current_->records.size() ||
            (target.whole == current_->records.size() && target.intra))
            return {{}, false};
        if (!std::includes(accepted.values.begin(), accepted.values.end(),
                           proof->required.values.begin(), proof->required.values.end()))
            return {{}, false};
        std::size_t span = 0, offset = 0;
        auto index = start.whole;
        for (auto it = position_at(start.whole);
             it != current_->records.end() && index <= target.whole; ++it, ++index) {
            auto const* record = &*it;
            auto begin = index == start.whole ? start.intra : 0;
            auto end = index == target.whole ? target.intra : visible_extent(record);
            if (begin > end || end > visible_extent(record) ||
                (index < target.whole && record->turn.state == TurnState::active))
                return {{}, false};
            if (begin == end)
                continue;
            if (!closed_at(record, end))
                return {{}, false};
            for (auto n = begin; n < end; ++n) {
                auto const* message = visible_at(record, n);
                if (span == proof->spans.size() ||
                    !submission_detail::admitted(message, &accepted) ||
                    (std::addressof(*message) != proof->spans[span].at(offset) &&
                     !submission_detail::message_equal(message, proof->spans[span].at(offset))))
                    return {{}, false};
                if (++offset == proof->spans[span].size()) {
                    ++span;
                    offset = 0;
                }
            }
        }
        return {{}, span == proof->spans.size()};
    }

  private:
    using FrozenCapture = std::variant<TableOutcome, FrozenSpanProof>;
    [[nodiscard]] FrozenCapture freeze_prefix(SubmissionPosition cut, std::string_view stamp,
                                              std::optional<BorrowedTurnTokens> borrowed,
                                              bool keep_borrows) const {
        if (!on_owner())
            return TableOutcome{TableCode::wrong_owner, "foreign frozen span owner"};
        if (!table_id_)
            return TableOutcome{TableCode::exhausted, "history table identity exhausted"};
        if (cut.whole > current_->records.size() ||
            (cut.intra && cut.whole == current_->records.size()))
            return TableOutcome{TableCode::invalid, "frozen span cut outside history"};
        if (stamp.empty())
            return TableOutcome{TableCode::invalid, "frozen span stamp missing"};
        FrozenSpanProof proof{table_id_, cut, {}};
        auto count = static_cast<std::size_t>(cut.whole) + bool(cut.intra);
        proof.turns.reserve(count);
        auto it = current_->records.cbegin();
        for (std::size_t i = 0; i < count; ++i, ++it) {
            bool live_view =
                borrowed && (borrowed->values.contains(it->token) ||
                             (it->draft && borrowed->values.contains(it->draft->base_token)));
            if (live_view && !keep_borrows)
                return TableOutcome{TableCode::unsupported, "portable compact view is borrowed"};
            auto extent = visible_extent(&*it);
            if (i >= cut.whole && cut.intra > extent)
                return TableOutcome{TableCode::invalid, "frozen span cut outside record"};
            auto end = i < cut.whole ? extent : static_cast<std::size_t>(cut.intra);
            if (end > extent || !closed_at(&*it, end))
                return TableOutcome{TableCode::schema, "frozen span contains open protocol"};
            FrozenTurnSpan frozen{it->turn.id, pin_span(&*it, 0, end), {}};
            if (borrowed)
                frozen.header.emplace(
                    it->turn.state, it->draft ? it->draft->revision : it->turn.revision,
                    it->turn.metadata, live_view ? it->token : 0, it->turn.conversation);
            proof.turns.push_back(transfer::move(frozen));
        }
        return proof;
    }

  public:
    template <class Visit>
    TableOutcome visit_compact_right(FrozenSpanPin const* proof, Visit visit) const {
        if (!on_owner() || proof->owner != owner_)
            return {TableCode::wrong_owner, "foreign compact successor owner"};
        if (!proof->value || proof->value->table != table_id_)
            return {TableCode::invalid, "foreign compact successor cut"};
        auto cut = proof->value->cut;
        if (cut.whole >= current_->records.size())
            return {};
        auto begin = cut.intra;
        for (auto it = position_at(cut.whole); it != current_->records.end(); ++it) {
            auto end = visible_extent(&*it);
            if (begin < end)
                if (auto status =
                        visit(&it->turn.metadata, pin_span(&*it, begin, end), it->turn.state);
                    !status)
                    return status;
            begin = 0;
        }
        return {};
    }
    // Forensic read only. Include open drafts, never publish or validate as a compact cut.
    [[nodiscard]] TableFrozenSpan diagnostic_history() const {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign diagnostic owner"}};
        FrozenSpanProof proof{0, {current_->records.size(), 0}, {}};
        proof.turns.reserve(current_->records.size());
        for (auto record = current_->records.cbegin(); record != current_->records.cend();
             ++record) {
            FrozenTurnSpan turn{
                record->turn.id, pin_span(&*record, 0, visible_extent(&*record)), {}};
            turn.header.emplace(record->turn.state,
                                record->draft ? record->draft->revision : record->turn.revision,
                                record->turn.metadata, 0, record->turn.conversation);
            proof.turns.push_back(transfer::move(turn));
        }
        return {{},
                {flux_foundry::make_lite_ptr<FrozenSpanProof const>(transfer::move(proof)), owner_,
                 "diagnostic"}};
    }
    [[nodiscard]] TableDiagnosticRight capture_diagnostic_right(SubmissionPosition cut) const {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign diagnostic R owner"}};
        if (cut.whole > current_->records.size() ||
            (cut.intra && cut.whole == current_->records.size()))
            return {{TableCode::invalid, "diagnostic cut outside history"}};
        DiagnosticRight snapshot;
        snapshot.spans.reserve(current_->records.size() - cut.whole);
        auto begin = cut.intra;
        for (auto at = position_at(cut.whole); at != current_->records.end(); ++at) {
            auto end = visible_extent(&*at);
            // Match physical boundary read semantics: an exhausted boundary
            // contributes no messages, while subsequent records remain visible.
            if (begin < end) {
                auto count = end - begin;
                if (count > std::numeric_limits<std::size_t>::max() - snapshot.count)
                    return {{TableCode::limit, "diagnostic R extent overflow"}};
                snapshot.spans.push_back(pin_span(&*at, static_cast<std::size_t>(begin), end));
                snapshot.count += count;
            }
            begin = 0;
        }
        return {{}, {flux_foundry::make_lite_ptr<DiagnosticRight const>(transfer::move(snapshot))}};
    }
    [[nodiscard]] TableFrozenSpan capture_frozen_span(SubmissionPosition cut,
                                                      std::string stamp) const {
        auto captured = freeze_prefix(cut, stamp, std::nullopt, false);
        if (std::holds_alternative<TableOutcome>(captured))
            return {std::get<TableOutcome>(transfer::move(captured))};
        return {{},
                {flux_foundry::make_lite_ptr<FrozenSpanProof const>(
                     std::get<FrozenSpanProof>(transfer::move(captured))),
                 owner_, transfer::move(stamp)}};
    }
    // Native-only compact captures rely on the exact sealed range proof and
    // the cut owner's value, not the compatibility digest of JSON spellings.
    // The same validate_frozen_span and publication fence consume this pin.
    [[nodiscard]] TableFrozenSource capture_owned_compact_source(OwnerStamp stamp) const {
        if (stamp.incarnation.empty() || stamp.cut_id.empty())
            return {{TableCode::invalid, "compact cut identity missing"}};
        const auto key = "native-cut:" + stamp.incarnation + ":" +
                         std::to_string(stamp.generation) + ":" + std::to_string(stamp.revision) +
                         ":" + stamp.cut_id;
        auto captured = freeze_prefix({stamp.whole, stamp.intra}, key, BorrowedTurnTokens{}, false);
        if (std::holds_alternative<TableOutcome>(captured))
            return {std::get<TableOutcome>(transfer::move(captured))};
        auto proof = std::get<FrozenSpanProof>(transfer::move(captured));
        auto* references = &proof.compact_reference_messages.emplace();
        bool summary_only = true;
        for (std::size_t position = 0; position < proof.turns.size(); ++position) {
            auto const* turn = &proof.turns[position];
            if (!turn->messages.size())
                summary_only = false;
            for (std::size_t i = 0; i < turn->messages.size(); ++i) {
                auto const* message = turn->messages.at(i);
                if (message->semantic_kind != "runtime_context_summary")
                    summary_only = false;
                if (message->metadata.contains("result_snapshots") ||
                    message->metadata.contains("_pal_result_state") ||
                    read_range::any(message->parts.begin(), message->parts.end(),
                                    [](auto const* part) {
                                        auto* result = std::get_if<ir::ToolResult>(part);
                                        return result && !result->snapshot_refs.empty();
                                    }))
                    references->push_back({position, i});
            }
        }
        return {{},
                {flux_foundry::make_lite_ptr<FrozenSpanProof const>(transfer::move(proof)), owner_,
                 key},
                summary_only};
    }
    [[nodiscard]] TableMixedSource capture_mixed_source(SubmissionPosition cut, std::string suffix,
                                                        BorrowedTurnTokens borrowed,
                                                        StampPrintable printable) const {
        auto captured = freeze_prefix(cut, suffix, transfer::move(borrowed), printable != nullptr);
        if (std::holds_alternative<TableOutcome>(captured))
            return {{std::get<TableOutcome>(transfer::move(captured))}};
        auto* proof = &std::get<FrozenSpanProof>(captured);
        auto* references = &proof->compact_reference_messages.emplace();
        struct Spelling {
            std::string lines, scratch;
            TableOutcome append(ir::Message const* message, StampPrintable printable) {
                return append_text_stamp(&lines, &scratch, message, printable);
            }
        } spelling;
        std::vector<std::size_t> offsets;
        std::vector<FrozenSpelling> spellings;
        ProjectionFacts facts;
        bool summary_only = true;
        for (std::size_t position = 0; position < proof->turns.size(); ++position) {
            auto const* turn = &proof->turns[position];
            auto token = turn->header->borrowed_token;
            if (token)
                spellings.emplace_back(
                    BorrowedFrozenTurn{position, turn->turn_id, token, turn->messages.size()});
            if (!spelling.lines.empty())
                spelling.lines += '\n';
            spelling.lines += turn->turn_id;
            if (!turn->messages.size())
                summary_only = false;
            for (std::size_t i = 0; i < turn->messages.size(); ++i) {
                auto const* message = turn->messages.at(i);
                if (message->semantic_kind != "runtime_context_summary")
                    summary_only = false;
                facts.observe_replay(message);
                if (message->metadata.contains("result_snapshots") ||
                    message->metadata.contains("_pal_result_state") ||
                    read_range::any(message->parts.begin(), message->parts.end(),
                                    [](auto const* part) {
                                        auto* result = std::get_if<ir::ToolResult>(part);
                                        return result && !result->snapshot_refs.empty();
                                    }))
                    references->push_back({position, i});
                if (!token) {
                    auto outcome = spelling.append(message, printable);
                    if (outcome)
                        continue;
                    if (!printable || outcome.code != TableCode::unsupported)
                        return {{outcome}};
                    auto encoded = ir::encode_message(message);
                    if (std::holds_alternative<ir::Error>(encoded))
                        return {{table_error(std::get<ir::Error>(transfer::move(encoded)))}};
                    spellings.emplace_back(std::get<ir::Json>(encoded).dump());
                }
                spelling.lines += '\n';
                spelling.lines += message->message_id;
                spelling.lines += ':';
                offsets.push_back(spelling.lines.size());
                spelling.lines.append(64, '0');
            }
        }
        auto body = flux_foundry::make_lite_ptr<FrozenSpanProof const>(
            std::get<FrozenSpanProof>(transfer::move(captured)));
        if (spellings.empty())
            return {seal_frozen_stamp(transfer::move(body), owner_, summary_only, suffix,
                                      spelling.lines),
                    {},
                    {},
                    transfer::move(facts)};
        FrozenStampDraft draft{transfer::move(body),
                               owner_,
                               summary_only,
                               transfer::move(suffix),
                               std::exchange(spelling.lines, {}),
                               transfer::move(offsets)};
        return {{},
                {flux_foundry::make_lite_ptr<FrozenStampDraft const>(transfer::move(draft))},
                transfer::move(spellings),
                transfer::move(facts)};
    }
    [[nodiscard]] TableFrozenSource capture_frozen_source(SubmissionPosition cut,
                                                          std::string suffix,
                                                          BorrowedTurnTokens borrowed) const {
        return capture_mixed_source(cut, transfer::move(suffix), transfer::move(borrowed), nullptr)
            .source;
    }
    [[nodiscard]] TableSuccess validate_frozen_span(FrozenSpanPin pin, SubmissionPosition expected,
                                                    std::string_view stamp) const {
        if (!on_owner() || pin.owner != owner_)
            return {{TableCode::wrong_owner, "foreign frozen span owner"}};
        if (!pin.value || pin.value->table != table_id_ || pin.value->cut != expected ||
            pin.stamp != stamp)
            return {{}, false};
        auto const* proof = &*pin.value;
        auto cut = proof->cut;
        if (cut.whole > current_->records.size() ||
            (cut.intra && cut.whole == current_->records.size()))
            return {{}, false};
        if (proof->turns.size() != static_cast<std::size_t>(cut.whole) + bool(cut.intra))
            return {{}, false};
        auto it = current_->records.cbegin();
        for (std::size_t i = 0; i < proof->turns.size(); ++i, ++it) {
            auto const* frozen = &proof->turns[i];
            auto extent = visible_extent(&*it);
            auto count = frozen->messages.size();
            if (frozen->turn_id != it->turn.id || count > extent ||
                (i < cut.whole && count != extent) || !closed_at(&*it, count))
                return {{}, false};
            // Shared sealed leaves prove their unchanged prefix. Verify only
            // detached drafts and the suffix whose ownership has actually changed.
            auto start = it->turn.messages.shared_prefix(
                frozen->messages.base, std::min(frozen->messages.end, base_extent(&*it)));
            for (auto n = start; n < count; ++n)
                if (!submission_detail::frozen_message_equal(visible_at(&*it, n),
                                                             frozen->messages.at(n)))
                    return {{}, false};
        }
        return {{}, true};
    }
    [[nodiscard]] TableSuccess validate_owned_compact_span(FrozenSpanPin pin,
                                                           OwnerStamp stamp) const {
        auto key = "native-cut:" + stamp.incarnation + ":" + std::to_string(stamp.generation) +
                   ":" + std::to_string(stamp.revision) + ":" + stamp.cut_id;
        auto matched = validate_frozen_span(pin, {stamp.whole, stamp.intra}, key);
        if (!matched.outcome || !matched.seen)
            return matched;
        auto it = current_->records.cbegin();
        for (auto frozen = pin.value->turns.cbegin(); frozen != pin.value->turns.cend(); ++frozen) {
            // Archive visibility and compact exclusions are sourced from the
            // record header as well as the sealed semantic messages.
            auto revision = it->draft ? it->draft->revision : it->turn.revision;
            if (!frozen->header || frozen->header->borrowed_token ||
                frozen->header->state != it->turn.state || frozen->header->revision != revision ||
                !submission_detail::frozen_json_equal(&frozen->header->metadata,
                                                      &it->turn.metadata) ||
                !submission_detail::turn_conversation_equal(&frozen->header->conversation,
                                                            &it->turn.conversation,
                                                            submission_detail::frozen_json_equal))
                return {{}, false};
            ++it;
        }
        return matched;
    }
    // Called synchronously under the Memory owner's read Lease. Context messages
    // may already follow the result, so use the publication position, never back().
    template <class Visit>
    bool visit_tool_result(std::string_view id, TableNumber token, std::size_t position,
                           std::string_view call_id, Visit visit) const {
        if (!on_owner())
            return false;
        auto it = current_->index.find(id);
        if (it == current_->index.end())
            return false;
        auto const* record = &*it->second;
        if (record->token != token.value || record->turn.state != TurnState::active ||
            position >= visible_extent(record))
            return false;
        auto const* message = visible_at(record, position);
        if (message->role != ir::Role::tool || message->parts.size() != 1)
            return false;
        auto* result = std::get_if<ir::ToolResult>(&message->parts.front());
        if (!result || result->call_id != call_id)
            return false;
        visit(lease::access::make_ro(*result));
        return true;
    }
    [[nodiscard]] TableBoundaryRead read_boundary(std::string_view id, TableNumber token,
                                                  TableNumber count, bool prefix) const {
        auto key = lookup(id);
        if (!key.outcome)
            return {key.outcome, {}};
        if (key.token.value != token.value)
            return {{TableCode::stale, "turn record changed"}, {}};
        auto const* record = &*current_->index.find(id)->second;
        auto extent = visible_extent(record);
        if (!count.value)
            return {{TableCode::invalid, "empty intra-turn cut"}, {}};
        if (count.value > extent || (!prefix && count.value == extent))
            return {{}, {}};
        auto begin = prefix ? 0 : static_cast<std::size_t>(count.value);
        auto end = prefix ? static_cast<std::size_t>(count.value) : extent;
        auto messages = ir::Json::array();
        messages.get_ref<ir::Json::array_t&>().reserve(end - begin);
        for (auto i = begin; i < end; ++i) {
            auto encoded = ir::encode_message(visible_at(record, i));
            if (std::holds_alternative<ir::Error>(encoded))
                return {table_error(std::get<ir::Error>(transfer::move(encoded))), {}};
            messages.push_back(std::get<ir::Json>(transfer::move(encoded)));
        }
        return {{},
                encode_turn_fields(&record->turn,
                                   record->draft ? record->draft->revision : record->turn.revision,
                                   transfer::move(messages))
                    .dump()};
    }
    [[nodiscard]] TableRead read(std::string_view id, TableNumber token) {
        auto key = lookup(id);
        if (!key.outcome)
            return {key.outcome, {}};
        if (key.token.value != token.value)
            return {{TableCode::stale, "turn record changed"}, {}};
        auto* record = &*current_->index.find(id)->second;
        if (!record->draft)
            return record->turn.render();
        auto batch = visible_series(record);
        if (std::holds_alternative<TableOutcome>(batch))
            return {std::get<TableOutcome>(transfer::move(batch)), {}};
        auto visible = Turn{record->turn.id,
                            record->turn.state,
                            record->draft->revision,
                            record->turn.metadata,
                            std::get<MessageSeries>(transfer::move(batch)),
                            record->turn.conversation};
        return visible.render();
    }
    [[nodiscard]] TableCutExtent restored_cut_extent(TableNumber position,
                                                     bool include_boundary) const {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        auto total = current_->records.size();
        if (!include_boundary || position.value >= total)
            return {{}, total, 0};
        auto record = current_->records.begin();
        std::advance(record, static_cast<std::ptrdiff_t>(position.value));
        return {{}, total, visible_extent(&*record)};
    }
    // Compare the old frozen prefix with the already prepared native
    // records, using the legacy payload equality contract. This is a cold
    // read: the caller sends the saved records once and receives scalar
    // cut facts. No restored message or table state escapes the owner.
  private:
    // A synchronous, non-escaping view of either the current table or its
    // detached candidate; no borrow survives the receipt.
    using RestoredInputs = std::variant<TurnInputs, ir::Json>;
    struct Restoration {
        RestoredInputs source;
        TableColdPrepared receipt{};
        [[nodiscard]] static std::size_t restored_count(RestoredInputs const* input) {
            if (auto* texts = std::get_if<TurnInputs>(input))
                return texts->payloads.size();
            return std::get<ir::Json>(*input).size();
        }
        [[nodiscard]] static ir::Result<ir::Json> restored_record(RestoredInputs const* input,
                                                                  std::size_t index) {
            if (auto* texts = std::get_if<TurnInputs>(input))
                return ir::parse_json(texts->payloads[index]);
            return std::get<ir::Json>(*input)[index];
        }
        [[nodiscard]] TableRestoreComparison compare_restored_data(Data const* data,
                                                                   TableNumber whole,
                                                                   TableNumber intra,
                                                                   bool full_inventory) const {
            auto total = data->records.size();
            if (whole.value > total || (intra.value && whole.value == total))
                return {{TableCode::invalid, "restored cut exceeds history"}};
            auto frozen_count = whole.value + bool(intra.value);
            if (restored_count(&source) != (full_inventory ? total : frozen_count))
                return {{TableCode::invalid, "restored source extent changed"}};
            TableRestoreComparison result{{}, intra.value, false};
            auto record = data->records.begin();
            for (std::size_t position = 0; position < frozen_count; ++position, ++record) {
                auto parsed = restored_record(&source, position);
                if (std::holds_alternative<ir::Error>(parsed))
                    return {table_error(std::get<ir::Error>(transfer::move(parsed)))};
                auto saved = std::get<ir::Json>(transfer::move(parsed));
                auto id = saved.find("turn_id"), messages = saved.find("messages");
                if (id == saved.end() || !id->is_string() || *id != record->turn.id ||
                    messages == saved.end() || !messages->is_array())
                    return {{TableCode::schema, "restored source record identity changed"}};
                auto frozen = position < whole.value ? messages->size() : intra.value;
                if (frozen > messages->size())
                    return {{TableCode::invalid, "restored source cut exceeds messages"}};
                std::set<std::string, std::less<>> ids;
                for (std::size_t i = 0; i < frozen; ++i) {
                    auto identity = (*messages)[i].find("message_id");
                    if (identity == (*messages)[i].end() || !identity->is_string())
                        return {{TableCode::schema, "restored source message identity missing"}};
                    ids.emplace(identity->get<std::string>());
                }
                std::size_t selected = 0;
                for (std::size_t i = 0; i < visible_extent(&*record); ++i) {
                    auto const* message = visible_at(&*record, i);
                    if (!ids.contains(message->message_id))
                        continue;
                    if (selected < frozen) {
                        auto encoded = ir::encode_message(message);
                        if (std::holds_alternative<ir::Error>(encoded))
                            return {table_error(std::get<ir::Error>(transfer::move(encoded)))};
                        if (!submission_detail::json_equal(&(std::get<ir::Json>(encoded)),
                                                           &(*messages)[selected]))
                            result.changed_left = true;
                    }
                    ++selected;
                }
                if (selected != frozen)
                    result.changed_left = true;
                if (position == whole.value)
                    result.intra = selected;
            }
            return result;
        }
        // Produce the complete detached owner stamp before the caller installs
        // any restored state. Generation exhaustion or identity creation failure
        // cannot leave a partially installed root.
        [[nodiscard]] TableRestoreStamp
        prepare_restored_stamp_data(Data const* data, OwnerStamp stamp, bool full_inventory) const {
            auto identity = [](std::string_view value) {
                return value.find_first_not_of(" \t\r\n\v\f") != value.npos &&
                       value.find('\0') == value.npos && ir::valid_utf8(value);
            };
            if (!identity(stamp.incarnation) || !identity(stamp.cut_id))
                return {{TableCode::schema, "invalid restored owner identity"}};
            auto compared =
                compare_restored_data(data, {stamp.whole}, {stamp.intra}, full_inventory);
            if (!compared.outcome)
                return {compared.outcome};
            stamp.intra = compared.intra;
            if (compared.changed_left) {
                if (stamp.generation == std::numeric_limits<std::uint64_t>::max() ||
                    stamp.revision == std::numeric_limits<std::uint64_t>::max())
                    return {{TableCode::exhausted, "restored owner generation exhausted"}};
                auto generated = closure_identity();
                if (std::holds_alternative<TableOutcome>(generated))
                    return {{TableCode::invalid, "recovery identity generation failed"}};
                auto id = std::get<std::string>(transfer::move(generated));
                std::erase(id, '-');
                stamp.cut_id.assign("recovery-" + id);
                ++stamp.generation;
                ++stamp.revision;
            }
            return {{}, transfer::move(stamp)};
        }
        // Cold legacy root import; normalized string representations from the
        // compatibility edge are values only. Shape, extent and generation
        // decisions belong to the same native owner as the prepared stamp.
        [[nodiscard]] TableRestoreStamp prepare_restored_root_value(Data const* data, ir::Json root,
                                                                    bool full_inventory) const {
            auto invalid = [](std::string_view reason) -> TableRestoreStamp {
                return {{TableCode::schema, reason}};
            };
            if (!root.is_object())
                return invalid("memory runtime snapshot history_root is invalid");
            for (auto item = root.cbegin(); item != root.cend(); ++item)
                if (item.key() != "incarnation" && item.key() != "left_generation" &&
                    item.key() != "cut" && item.key() != "abandoned_run")
                    return invalid("memory runtime snapshot history_root has unknown fields");
            auto incarnation = root.find("incarnation"), cut = root.find("cut");
            if (incarnation == root.end() || !incarnation->is_string() ||
                incarnation->get_ptr<const std::string*>()->empty())
                return invalid("memory runtime snapshot history_root has no incarnation");
            if (cut == root.end() || !cut->is_object())
                return invalid("memory runtime snapshot history_root has no cut");
            for (auto item = cut->cbegin(); item != cut->cend(); ++item)
                if (item.key() != "turn_count" && item.key() != "intra_messages" &&
                    item.key() != "revision" && item.key() != "cut_id")
                    return invalid("memory runtime snapshot history_root cut has unknown fields");
            auto natural = [](ir::Json const* object,
                              char const* key) -> std::optional<std::uint64_t> {
                auto value = object->find(key);
                if (value == object->end() || !value->is_number_integer())
                    return {};
                if (!value->is_number_unsigned() && value->get<std::int64_t>() < 0)
                    return {};
                return value->get<std::uint64_t>();
            };
            auto generation = natural(&root, "left_generation");
            auto whole = natural(&*cut, "turn_count"), intra = natural(&*cut, "intra_messages"),
                 revision = natural(&*cut, "revision");
            auto cut_id = cut->find("cut_id");
            if (!generation)
                return invalid("memory runtime snapshot history_root left_generation is invalid");
            if (!whole || !intra || !revision)
                return invalid("memory runtime snapshot history_root cut counters are invalid");
            if (cut_id == cut->end() || !cut_id->is_string() ||
                cut_id->get_ptr<const std::string*>()->empty())
                return invalid("memory runtime snapshot history_root cut has no cut_id");
            if (auto abandoned = root.find("abandoned_run");
                abandoned != root.end() && !abandoned->is_null()) {
                if (!abandoned->is_object())
                    return invalid("memory runtime snapshot history_root abandoned_run is invalid");
                auto run_id = abandoned->find("run_id");
                if (run_id == abandoned->end() || !run_id->is_string() ||
                    run_id->get_ptr<const std::string*>()->empty())
                    return invalid("memory runtime snapshot history_root abandoned_run is invalid");
            }
            return prepare_restored_stamp_data(data,
                                               {incarnation->get<std::string>(),
                                                cut_id->get<std::string>(), *whole, *intra,
                                                *revision, *generation},
                                               full_inventory);
        }

        [[nodiscard]] TableColdPrepared stage(TurnTable* table, std::string repair_root) {
            if (!table->on_owner())
                return {{TableCode::wrong_owner, "foreign cold history owner"}};
            if (!table->current_->records.empty() || !table->pending_.empty())
                return {{TableCode::invalid, "cold history candidate is not empty"}};

            auto prepared = table->prepare_values(
                TableChange::replace_all, restored_count(&source),
                [this, repair_root = transfer::move(repair_root),
                 receipt = &this->receipt](std::size_t i) -> TurnResult {
                    auto value = restored_record(&source, i);
                    if (std::holds_alternative<ir::Error>(value))
                        return table_error(std::get<ir::Error>(transfer::move(value)));
                    auto decoded = cold_record::decode_value(
                        std::get<ir::Json>(transfer::move(value)), repair_root);
                    if (std::holds_alternative<TableOutcome>(decoded))
                        return std::get<TableOutcome>(transfer::move(decoded));
                    auto row = std::get<cold_record::Record>(transfer::move(decoded));
                    auto state = row.state == "active"        ? TurnState::active
                                 : row.state == "settled"     ? TurnState::settled
                                 : row.state == "interrupted" ? TurnState::interrupted
                                                              : TurnState::aborted;
                    auto decoded_turn =
                        validate_turn({std::exchange(row.id, {}), state, row.revision,
                                       std::exchange(row.metadata, {}),
                                       MessageSeries(std::exchange(row.messages, {}))});
                    if (auto* value = std::get_if<DecodedTurn>(&decoded_turn);
                        value && value->value.conversation.tracked())
                        receipt->conversation_turns.push_back(value->value.id);
                    return decoded_turn;
                });
            if (!prepared.outcome)
                return {prepared.outcome};
            auto pending = table->pending_.find(prepared.ticket.value);
            if (pending == table->pending_.end())
                return {{TableCode::wrong_ticket, "missing cold history candidate"}};
            auto const* summary = &pending->second.data.summary;
            if (!summary->source_id.empty()) {
                auto record = pending->second.data.index.find(summary->turn_id);
                if (record == pending->second.data.index.end()) {
                    auto discarded = table->abort(prepared.ticket);
                    return {discarded
                                ? TableOutcome{TableCode::schema, "missing cold summary record"}
                                : discarded};
                }
                receipt.summary_turn.assign(summary->turn_id);
                receipt.summary.emplace(
                    summary_presentation((*record->second->turn.messages)[summary->position],
                                         &record->second->turn.metadata));
            }
            receipt.ticket.value = prepared.ticket.value;
            return {{},
                    receipt.ticket,
                    transfer::move(prepared).tokens,
                    std::exchange(receipt.conversation_turns, {}),
                    std::exchange(receipt.summary_turn, {}),
                    std::exchange(receipt.summary, {})};
        }
    };

  public:
    [[nodiscard]] TableRestoreStamp prepare_restored_stamp(TurnInputs original,
                                                           OwnerStamp stamp) const {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        Restoration restored{transfer::move(original)};
        return restored.prepare_restored_stamp_data(&*current_, transfer::move(stamp), false);
    }
    [[nodiscard]] TableRestoreStamp prepare_restored_root(TurnInputs original,
                                                          std::string payload) const {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        auto parsed = ir::parse_json(payload);
        if (std::holds_alternative<ir::Error>(parsed))
            return {table_error(std::get<ir::Error>(transfer::move(parsed)))};
        Restoration restored{transfer::move(original)};
        return restored.prepare_restored_root_value(
            &*current_, std::get<ir::Json>(transfer::move(parsed)), false);
    }
    // The table owner exclusively refreshes derived reference caches. Only
    // detached values survive this call; no borrowed record crosses the lane.
    [[nodiscard]] TableCheckpoint checkpoint(CheckpointCursor prior) {
        return checkpoint(transfer::move(prior), nullptr);
    }
    [[nodiscard]] TableCheckpoint checkpoint(CheckpointCursor prior, RoundCapture* round) {
        if (round) {
            round->pending.reset();
            round->reused = 0;
        }
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        if (!table_id_)
            return {{TableCode::exhausted, "history table identity exhausted"}};
        std::map<std::string, std::uint64_t, std::less<>> old;
        if (prior.table == table_id_) {
            for (auto key = prior.keys.cbegin(); key != prior.keys.cend(); ++key)
                if (!key->token || !old.emplace(key->id, key->token).second)
                    return {{TableCode::invalid, "invalid checkpoint cursor"}};
        }
        auto current = index();
        std::vector<bool> changes;
        changes.reserve(current.keys.size());
        std::size_t changed_count = 0;
        for (auto key = current.keys.cbegin(); key != current.keys.cend(); ++key) {
            auto previous = old.find(key->id);
            bool modified = previous == old.end() || previous->second != key->token;
            changes.push_back(modified);
            changed_count += modified;
        }
        // A different table identity starts a new full capture. A same-table
        // delta retains its exact base and only emits the modified rows.
        CheckpointCursor cursor{table_id_, transfer::move(current).keys};
        CheckpointBufferSink packed(max_checkpoint_capture_bytes);
        if (!packed.begin(&cursor, &prior, changed_count))
            return {{packed.exceeded() || changed_count > std::numeric_limits<std::uint32_t>::max()
                         ? TableCode::limit
                         : TableCode::invalid,
                     "checkpoint envelope refused"}};
        // Only a single changed row can own the final array in this delta.
        // Keep the conventional encoder for every other layout.
        if (round && changed_count == 1) {
            auto i = std::size_t{};
            Record* changed = nullptr;
            bool eligible = true;
            for (auto row = current_->records.begin(); row != current_->records.end(); ++row) {
                if (changes[i++])
                    changed = &*row;
                else if (row->refs_token != row->token || !row->references.empty()) {
                    eligible = false;
                    break;
                }
            }
            if (eligible && changed) {
                auto visible = visible_series(changed);
                if (std::holds_alternative<TableOutcome>(visible))
                    return {std::get<TableOutcome>(transfer::move(visible))};
                auto messages = std::get<MessageSeries>(transfer::move(visible));
                auto* previous = &round->prefix;
                auto n = previous->source ? previous->source->size() : 0;
                if (!n || messages.shared_prefix(previous->source, n) != n)
                    n = 0;
                auto bytes = n ? previous->body_size : 0;
                CheckpointBufferSink tail(max_checkpoint_capture_bytes - bytes);
                for (auto item = messages->from(n); item != messages->end(); ++item) {
                    auto encoded = ir::encode_message(*item);
                    if (std::holds_alternative<ir::Error>(encoded))
                        return {table_error(std::get<ir::Error>(transfer::move(encoded)))};
                    auto const* message = &std::get<ir::Json>(encoded);
                    // Any reference goes through the ordinary inventory and custody proof.
                    if (message->at("metadata").contains("result_snapshots") ||
                        read_range::any(message->at("parts").cbegin(), message->at("parts").cend(),
                                        [](auto const* part) {
                                            return part->contains("snapshot_refs") &&
                                                   !part->at("snapshot_refs").empty();
                                        })) {
                        eligible = false;
                        break;
                    }
                    if (!tail.append(message))
                        return {{TableCode::limit, "checkpoint capture exceeds transfer bound"}};
                }
                if (eligible) {
                    auto header = encode_turn_fields(&changed->turn,
                                                     changed->draft ? changed->draft->revision
                                                                    : changed->turn.revision,
                                                     ir::Json::array());
                    bytes += tail.size();
                    if (!packed.begin_messages(&header, messages->size()) ||
                        bytes > max_checkpoint_capture_bytes - packed.size())
                        return {{TableCode::limit, "checkpoint capture exceeds transfer bound"}};
                    auto runs = n ? previous->runs : std::vector<PackedRound::Run>{};
                    if (tail.size())
                        runs.emplace_back(flux_foundry::in_place, tail.finish());
                    round->pending.emplace(PackedRound{packed.finish(), runs, bytes});
                    round->reused = n;
                    round->prefix.source.publish(transfer::move(messages));
                    lease::access::make_rw(round->prefix.runs).assign(transfer::move(runs));
                    round->prefix.body_size = bytes;
                    return {{}, transfer::move(cursor), {}, "[]"};
                }
            }
        }
        auto refs = ir::Json::array();
        std::size_t position = 0;
        for (auto record = current_->records.begin(); record != current_->records.end(); ++record) {
            bool modified = changes[position++];
            if (modified || record->refs_token != record->token) {
                auto encoded = [record]() -> EncodedTurn {
                    if (record->draft) {
                        auto batch = visible_series(&*record);
                        if (std::holds_alternative<TableOutcome>(batch))
                            return {std::get<TableOutcome>(transfer::move(batch))};
                        auto visible = Turn{record->turn.id,
                                            record->turn.state,
                                            record->draft->revision,
                                            record->turn.metadata,
                                            std::get<MessageSeries>(transfer::move(batch)),
                                            record->turn.conversation};
                        return visible.encode();
                    }
                    return record->turn.encode();
                }();
                if (std::holds_alternative<TableOutcome>(encoded))
                    return {std::get<TableOutcome>(transfer::move(encoded))};
                auto* value = &std::get<ir::Json>(encoded);
                if (record->refs_token != record->token) {
                    auto references = checkpoint_references(value);
                    if (std::holds_alternative<TableOutcome>(references))
                        return {std::get<TableOutcome>(transfer::move(references))};
                    wire_json::replace(&record->references,
                                       std::get<ir::Json>(transfer::move(references)));
                    record->refs_token = record->token;
                }
                if (modified && !packed.append(value))
                    return {{TableCode::limit, "checkpoint capture exceeds transfer bound"}};
            }
            for (auto reference = record->references.cbegin();
                 reference != record->references.cend(); ++reference)
                refs.push_back(*reference);
        }
        auto references = refs.dump();
        if (references.size() > max_checkpoint_capture_bytes)
            return {{TableCode::limit, "checkpoint capture exceeds transfer bound"}};
        return {{}, transfer::move(cursor), packed.finish(), transfer::move(references)};
    }
    // Both detached views are captured in one native owner call. No caller
    // reconstitutes a history IR or observes a later turn between the views.
    // Shared full projection for detached diagnostic rows and reset staging.
    // Index-only reconciliation still never creates a body.
    [[nodiscard]] std::variant<ArchiveProjection, TableOutcome> project_complete_archive() {
        ArchiveProjection projection;
        projection.compact_ids.emplace();
        for (auto record = current_->records.begin(); record != current_->records.end(); ++record) {
            auto visible = visible_series(&*record);
            if (std::holds_alternative<TableOutcome>(visible))
                return std::get<TableOutcome>(transfer::move(visible));
            auto series = std::get<MessageSeries>(transfer::move(visible));
            auto extent = series->size();
            SubmissionSpan span{transfer::move(series), 0, extent, {}};
            auto outcome = projection.append(&record->turn.id, &record->turn.conversation,
                                             transfer::move(span));
            if (!outcome)
                return outcome;
        }
        auto finalized = projection.finalize();
        if (!finalized)
            return finalized;
        return projection;
    }
    [[nodiscard]] ResetRecoveryProof capture_reset_recovery() {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}};
        if (!table_id_)
            return {{TableCode::exhausted, "history table identity exhausted"}};
        auto current = index();
        ResetRecoveryProof proof{{}, {table_id_, transfer::move(current).keys}};
        auto count = proof.cursor.keys.size();
        if (count > std::numeric_limits<std::uint32_t>::max())
            return {{TableCode::limit, "checkpoint capture exceeds transfer bound"}};
        CheckpointCursor empty{};
        auto payload = checkpoint_payload(&proof.cursor, &empty, ir::Json::array());
        auto header = checkpoint_packed_size(&payload, max_checkpoint_capture_bytes);
        // Empty changed array already contributed its one-byte marker. Account
        // only for the array header growth at the actual number of turn rows.
        std::size_t additional = count <= 15 ? 0 : count <= 65535 ? 2 : 4;
        if (!header || additional > max_checkpoint_capture_bytes - *header)
            return {{TableCode::limit, "checkpoint capture exceeds transfer bound"}};
        proof.packed_size = *header + additional;
        proof.turns.reserve(count);
        auto refs = ir::Json::array();
        for (auto record = current_->records.begin(); record != current_->records.end(); ++record) {
            auto visible = visible_series(&*record);
            if (std::holds_alternative<TableOutcome>(visible))
                return {std::get<TableOutcome>(transfer::move(visible))};
            Turn saved{record->turn.id,
                       record->turn.state,
                       record->draft ? record->draft->revision : record->turn.revision,
                       record->turn.metadata,
                       std::get<MessageSeries>(transfer::move(visible)),
                       record->turn.conversation};
            // Validate the same per-record IR as the normal checkpoint. The
            // encoded temporary dies per row; no whole checkpoint DOM is retained.
            auto encoded = saved.encode();
            if (std::holds_alternative<TableOutcome>(encoded))
                return {std::get<TableOutcome>(transfer::move(encoded))};
            auto const* row = &std::get<ir::Json>(encoded);
            auto bytes =
                checkpoint_packed_size(row, max_checkpoint_capture_bytes - proof.packed_size);
            if (!bytes)
                return {{TableCode::limit, "checkpoint capture exceeds transfer bound"}};
            proof.packed_size += *bytes;
            if (record->refs_token != record->token) {
                auto references = checkpoint_references(row);
                if (std::holds_alternative<TableOutcome>(references))
                    return {std::get<TableOutcome>(transfer::move(references))};
                wire_json::replace(&record->references,
                                   std::get<ir::Json>(transfer::move(references)));
                record->refs_token = record->token;
            }
            for (auto reference = record->references.cbegin();
                 reference != record->references.cend(); ++reference)
                refs.push_back(*reference);
            proof.turns.push_back(transfer::move(saved));
        }
        proof.references.assign(refs.dump());
        if (proof.references.size() > max_checkpoint_capture_bytes)
            return {{TableCode::limit, "checkpoint capture exceeds transfer bound"}};
        return proof;
    }
    [[nodiscard]] TableResetArchiveCheckpoint
    checkpoint_reset_archive(persistence::archive_reference::ResetRequest request) {
        auto captured = capture_reset_recovery();
        if (!captured.outcome)
            return {transfer::move(captured), {TableCode::invalid, "checkpoint capture refused"}};
        // The archive and recovery receipt share one capture, including the visible draft.
        auto archived = captured.archive();
        if (std::holds_alternative<TableOutcome>(archived))
            return {transfer::move(captured), std::get<TableOutcome>(transfer::move(archived))};
        auto prepared = persistence::archive_reference::prepare_reset(
            transfer::move(request), std::get<ir::Json>(transfer::move(archived)));
        using Code = persistence::archive_reference::Code;
        if (prepared.code == Code::ok)
            return {transfer::move(captured), {}, std::exchange(prepared.batch, {}), {}};
        if (prepared.code == Code::legacy_comparison)
            return {transfer::move(captured), {}, {}, std::exchange(prepared.legacy_rows, {})};
        return {transfer::move(captured),
                {prepared.code == Code::limit ? TableCode::limit : TableCode::schema,
                 "reset archive preparation refused"}};
    }

  private:
    struct ArchiveMembershipProjection {
        ArchiveProjection value;
        std::size_t projected, reused;
    };
    [[nodiscard]] std::variant<ArchiveMembershipProjection, TableOutcome>
    collect_archive_membership() {
        ArchiveProjection projection;
        projection.compact_ids.emplace();
        projection.identities_only = true;
        std::size_t projected = 0, reused = 0;
        for (auto record = current_->records.begin(); record != current_->records.end(); ++record) {
            if (!record->archive_index || record->archive_index->token != record->token) {
                auto visible = visible_series(&*record);
                if (std::holds_alternative<TableOutcome>(visible))
                    return std::get<TableOutcome>(transfer::move(visible));
                auto series = std::get<MessageSeries>(transfer::move(visible));
                auto extent = series->size();
                ArchiveProjection one;
                one.identities_only = true;
                one.compact_ids.emplace();
                SubmissionSpan span{transfer::move(series), 0, extent, {}};
                auto outcome =
                    one.append(&record->turn.id, &record->turn.conversation, transfer::move(span));
                if (!outcome)
                    return outcome;
                record->archive_index.reset(
                    std::make_unique<ArchiveRecordIndex>(
                        ArchiveRecordIndex{record->token,
                                           std::exchange(one.identities, {}),
                                           {one.compact_ids->begin(), one.compact_ids->end()}})
                        .release());
                ++projected;
            } else
                ++reused;
            // Global first-occurrence order is recomposed from record facts.
            // The record owner retains the small immutable derived cache.
            for (auto item = record->archive_index->identities.cbegin();
                 item != record->archive_index->identities.cend(); ++item)
                projection.emit_identity(item->id, item->timestamp);
            projection.compact_ids->insert(record->archive_index->compact_ids.begin(),
                                           record->archive_index->compact_ids.end());
        }

        return ArchiveMembershipProjection{transfer::move(projection), projected, reused};
    }

  public:
    // One exact whole active record may remain outside the frozen L.
    // It must be the sole right tail, with no unpublished assistant draft.
    // This is a value guard; the caller still owns its logical turn.
    [[nodiscard]] TableOutcome validate_active_tail(TurnKey target) const {
        auto key = lookup(target.id);
        if (!key.outcome)
            return key.outcome;
        auto active = is_active(target.id);
        if (!active.outcome)
            return active.outcome;
        auto draft = open_round(target.id);
        if (!draft.outcome)
            return draft.outcome;
        if (!target.token || key.token.value != target.token || !active.seen || draft.token.value)
            return {TableCode::stale, "compact active tail changed or has an open round"};
        return {};
    }
    [[nodiscard]] TableOutcome
    validate_owned_compact_boundary(OwnerStamp stamp, std::optional<TurnKey> active) const {
        if (!stamp.whole || stamp.intra)
            return {TableCode::invalid, "compact requires nonempty closed left"};
        auto extent = restored_cut_extent({stamp.whole}, false);
        auto closed = promotable({0, 0}, false);
        if (!extent.outcome)
            return extent.outcome;
        if (!closed.outcome)
            return closed.outcome;
        if (stamp.whole > extent.total || closed.position.intra)
            return {TableCode::stale, "compact cut changed"};
        if (!active)
            return closed.position.whole == extent.total
                       ? TableOutcome{}
                       : TableOutcome{TableCode::stale, "compact requires idle closed history"};
        if (stamp.whole != closed.position.whole || extent.total - stamp.whole != 1)
            return {TableCode::stale, "compact requires exactly one active right record"};
        return validate_active_tail(*transfer::move(active));
    }
    // The published stamp remains the CAS authority until install. Only the
    // pinned source and its successor use this prospective round boundary.
    [[nodiscard]] std::variant<OwnerStamp, TableOutcome>
    compact_extent(OwnerStamp stamp, std::optional<TurnKey> active) const {
        if (!active) {
            if (auto valid = validate_owned_compact_boundary(stamp, {}); !valid)
                return valid;
            return stamp;
        }
        if (!on_owner())
            return TableOutcome{TableCode::wrong_owner, "foreign compact extent owner"};
        if (auto valid = validate_active_tail(*active); !valid)
            return valid;
        auto closed = promotable({}, false);
        if (!closed.outcome)
            return closed.outcome;
        if (stamp.whole != closed.position.whole || stamp.whole + 1 != current_->records.size())
            return TableOutcome{TableCode::stale,
                                "compact requires exactly one active right record"};
        auto const* record = &current_->records.back();
        auto extent = visible_extent(record);
        if (complete_extent(record) != extent || !closed_at(record, extent))
            return TableOutcome{TableCode::stale, "compact requires a sealed round"};
        // Never include user input or context appended after the last reply.
        // Only a fully settled protocol boundary can own the tool references.
        auto end = extent;
        while (end) {
            auto role = visible_at(record, end - 1)->role;
            if (role == ir::Role::assistant || role == ir::Role::tool)
                break;
            --end;
        }
        if (end < stamp.intra || !closed_at(record, end))
            return TableOutcome{TableCode::stale, "compact round boundary changed"};
        if (!stamp.whole && !end)
            return TableOutcome{TableCode::invalid, "compact requires nonempty closed left"};
        if (end) {
            for (auto i = end; i < extent; ++i) {
                auto const* pending = visible_at(record, i);
                if (pending->metadata.contains("result_snapshots") ||
                    pending->metadata.contains("_pal_result_state") ||
                    read_range::any(pending->parts.begin(), pending->parts.end(),
                                    [](auto const* part) {
                                        return std::holds_alternative<ir::ToolResult>(*part);
                                    }))
                    return TableOutcome{TableCode::schema,
                                        "unsettled compact suffix owns a result"};
            }
        }
        stamp.intra = end;
        return stamp;
    }
    [[nodiscard]] TableArchiveMembership archive_membership(CheckpointCursor const* observed,
                                                            std::optional<TurnKey> active) {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign archive membership owner"}};
        if (!observed->table || observed->table != table_id_)
            return {{TableCode::stale, "foreign archive checkpoint table"}};
        auto keys = index();
        if (!keys.outcome)
            return {keys.outcome};
        if (keys.keys != observed->keys)
            return {{TableCode::stale, "archive membership differs from checkpoint"}};
        auto closed = promotable({0, 0}, false);
        if (!closed.outcome)
            return {closed.outcome};
        if (active) {
            if (closed.position.intra || keys.keys.empty() ||
                closed.position.whole != keys.keys.size() - 1 || keys.keys.back() != *active)
                return {
                    {TableCode::stale, "archive membership active tail differs from checkpoint"}};
            if (auto valid = validate_active_tail(*transfer::move(active)); !valid)
                return {valid};
        } else if (closed.position.whole != keys.keys.size() || closed.position.intra)
            return {{TableCode::unsupported, "archive membership requires closed records"}};
        auto projected = collect_archive_membership();
        if (std::holds_alternative<TableOutcome>(projected))
            return {std::get<TableOutcome>(transfer::move(projected))};
        auto value = std::get<ArchiveMembershipProjection>(transfer::move(projected));
        TableArchiveMembership result;
        result.live.reserve(value.value.identities.size());
        for (auto item = value.value.identities.begin(); item != value.value.identities.end();
             ++item)
            result.live.push_back(std::exchange(item->id, {}));
        result.compact_ids.assign(value.value.compact_ids->begin(), value.value.compact_ids->end());
        return result;
    }
    [[nodiscard]] TableArchiveMembership archive_membership(CheckpointCursor const* observed) {
        return archive_membership(observed, {});
    }

    [[nodiscard]] TableArchiveCheckpoint checkpoint_archive(CheckpointCursor prior,
                                                            bool identities_only) {
        auto captured = checkpoint(transfer::move(prior));
        if (!captured.outcome)
            return {
                transfer::move(captured), {TableCode::invalid, "checkpoint capture refused"}, {}};
        if (!identities_only) {
            auto projected = project_complete_archive();
            if (std::holds_alternative<TableOutcome>(projected))
                return {transfer::move(captured),
                        std::get<TableOutcome>(transfer::move(projected)),
                        {}};
            auto projection = std::get<ArchiveProjection>(transfer::move(projected));
            auto encoded = projection.rows.dump();
            if (encoded.size() > 256ull * 1024 * 1024)
                return {transfer::move(captured),
                        {TableCode::limit, "archive capture exceeds transfer bound"},
                        {}};
            return {transfer::move(captured),
                    {},
                    transfer::move(encoded),
                    {projection.compact_ids->begin(), projection.compact_ids->end()}};
        }
        if (merged_archive_index_) {
            if (merged_archive_index_->keys == captured.cursor.keys) {
                auto reused = captured.cursor.keys.size();
                return {
                    transfer::move(captured),       {}, {},     merged_archive_index_->compact_ids,
                    merged_archive_index_->encoded, 0,  reused, true};
            }
            // A changed order or record revision never publishes the former merge.
            merged_archive_index_.reset();
        }
        auto collected = collect_archive_membership();
        if (std::holds_alternative<TableOutcome>(collected))
            return {
                transfer::move(captured), std::get<TableOutcome>(transfer::move(collected)), {}};
        auto facts = std::get<ArchiveMembershipProjection>(transfer::move(collected));
        auto* projection = &facts.value;
        auto projected = facts.projected, reused = facts.reused;
        auto indices = ir::Json::array();
        indices.get_ref<ir::Json::array_t&>().reserve(projection->identities.size());
        for (auto item = projection->identities.begin(); item != projection->identities.end();
             ++item)
            indices.push_back(
                ir::Json::array({std::exchange(item->id, {}), std::exchange(item->timestamp, {})}));
        auto encoded = indices.dump();
        if (encoded.size() > 256ull * 1024 * 1024)
            return {transfer::move(captured),
                    {TableCode::limit, "archive capture exceeds transfer bound"},
                    {}};
        std::vector<std::string> compact_ids{projection->compact_ids->begin(),
                                             projection->compact_ids->end()};
        // Cap the extra detached cache, including key/ID storage. Large
        // indices still produce identical receipts without retention.
        auto remaining = max_merged_archive_cache_bytes;
        auto charge = [remaining = &remaining](std::size_t bytes) {
            if (bytes > *remaining)
                return false;
            *remaining -= bytes;
            return true;
        };
        auto fits = charge(sizeof(MergedArchiveIndex)) && charge(encoded.size());
        for (auto key = captured.cursor.keys.cbegin(); key != captured.cursor.keys.cend(); ++key)
            if (fits)
                fits = charge(sizeof(TurnKey)) && charge(key->id.size());
        for (auto id = compact_ids.cbegin(); id != compact_ids.cend(); ++id)
            if (fits)
                fits = charge(sizeof(std::string)) && charge(id->size());
        if (fits)
            merged_archive_index_.emplace(
                MergedArchiveIndex{captured.cursor.keys, encoded, compact_ids});

        return {transfer::move(captured), {},        {},     transfer::move(compact_ids),
                transfer::move(encoded),  projected, reused, false};
    }
    [[nodiscard]] TablePosition restrict_compact_cut(FrozenSpanPin pin,
                                                     SubmissionPosition floor) const {
        if (!pin.value)
            return {{TableCode::invalid, "missing frozen compact span"}};
        auto const* proof = &*pin.value;
        auto fence = validate_frozen_span(pin, proof->cut, pin.stamp);
        if (!fence.outcome)
            return {fence.outcome};
        if (!fence.seen)
            return {{TableCode::stale, "frozen compact span changed"}};
        if (floor > proof->cut ||
            (floor.intra && (floor.whole >= proof->turns.size() ||
                             floor.intra > proof->turns[floor.whole].messages.size())))
            return {{TableCode::invalid, "compact floor outside capture"}};
        auto summary_only = [](SubmissionSpan const* span, std::size_t count) {
            if (!count)
                return false;
            for (std::size_t n = 0; n < count; ++n)
                if (span->at(n)->semantic_kind != "runtime_context_summary")
                    return false;
            return true;
        };
        for (std::size_t i = 0; i < floor.whole + bool(floor.intra); ++i) {
            auto const* span = &proof->turns[i].messages;
            auto count = i == floor.whole ? floor.intra : span->size();
            if (!summary_only(span, count))
                return {{}, floor};
        }
        std::vector<SubmissionPosition> candidates;
        auto record = position_at(floor.whole);
        for (std::size_t i = floor.whole; i < proof->turns.size(); ++i, ++record) {
            auto const* span = &proof->turns[i].messages;
            if (summary_only(span, span->size()))
                continue;
            auto end = std::min(span->size(), complete_extent(&*record));
            for (std::size_t n = 1; n <= end; ++n) {
                auto role = span->at(n - 1)->role;
                if ((role != ir::Role::assistant && role != ir::Role::tool) ||
                    !closed_at(&*record, n))
                    continue;
                SubmissionPosition where = i < proof->cut.whole && n == span->size()
                                               ? SubmissionPosition{i + 1, 0}
                                               : SubmissionPosition{i, n};
                if (floor < where && where < proof->cut)
                    candidates.push_back(where);
            }
        }
        if (candidates.empty())
            return {{TableCode::missing, "no smaller complete compact source"}};
        return {{}, candidates[candidates.size() / 2]};
    }
    [[nodiscard]] TableLookup open_round(std::string_view id) const noexcept {
        auto key = lookup(id);
        if (!key.outcome)
            return key;
        if (!current_->index.find(id)->second->phase.open())
            return {{}, {}};
        return key;
    }
    [[nodiscard]] TableRead read_base(std::string_view id, TableNumber token) const {
        auto key = lookup(id);
        if (!key.outcome)
            return {key.outcome, {}};
        auto const* record = &*current_->index.find(id)->second;
        auto base_token = record->draft ? record->draft->base_token : record->token;
        if (base_token != token.value)
            return {{TableCode::stale, "round base changed"}, {}};
        return record->turn.render();
    }
    [[nodiscard]] TableRoundRead read_round(std::string_view id, TableNumber token) const {
        auto key = lookup(id);
        if (!key.outcome)
            return {key.outcome, {}};
        if (key.token.value != token.value)
            return {{TableCode::stale, "round changed"}, {}};
        auto const* draft = &current_->index.find(id)->second->draft;
        if (!*draft)
            return {{}, {}};
        auto encoded = ir::encode_message(&(*draft)->message);
        if (std::holds_alternative<ir::Error>(encoded))
            return {table_error(std::get<ir::Error>(transfer::move(encoded))), {}};
        return {{},
                RoundWire{(*draft)->base_token, (*draft)->revision, (*draft)->prefix_count,
                          (*draft)->message.message_id, std::get<ir::Json>(encoded).dump()}};
    }
    template <bool owned_stamp = false>
    [[nodiscard]] TableLookup stream_assistant(std::string_view id, std::string_view payload) {
        auto key = lookup(id);
        if (!key.outcome)
            return key;
        auto* record = &*current_->index.find(id)->second;
        auto admitted = fragment_admission(record);
        if (!admitted)
            return {admitted, {}};
        auto parsed = ir::parse_json(payload);
        if (std::holds_alternative<ir::Error>(parsed))
            return {table_error(std::get<ir::Error>(transfer::move(parsed))), {}};
        auto decoded = ir::decode_message(std::get<ir::Json>(transfer::move(parsed)));
        if (std::holds_alternative<ir::Error>(decoded))
            return {table_error(std::get<ir::Error>(transfer::move(decoded))), {}};
        auto message = std::get<ir::Message>(transfer::move(decoded));
        if constexpr (owned_stamp) {
            auto stamp = conversation_stamp(std::string(id), message.message_id,
                                            message.owner.conversation.timestamp);
            if (!stamp.outcome)
                return {stamp.outcome, {}};
            if (stamp.payload)
                transfer::install(&message.owner.conversation.timestamp,
                                  *std::exchange(stamp.payload, std::nullopt));
        }
        return accept_fragment(record, transfer::move(message));
    }
    // Native codecs can pass an already validated, sealed one-message value.
    // Only the changing draft is copied; no compatibility JSON is involved.
    [[nodiscard]] TableLookup stream_assistant_value(std::string_view id,
                                                     ir::MessageBatch const* value) {
        auto key = lookup(id);
        if (!key.outcome)
            return key;
        auto* record = &*current_->index.find(id)->second;
        auto admitted = fragment_admission(record);
        if (!admitted)
            return {admitted, {}};
        if (!*value || (*value)->size() != 1)
            return {{TableCode::schema, "stream requires one sealed message"}, {}};
        return accept_fragment(record, (*value)->front());
    }
    template <bool owned_stamp = false>
    [[nodiscard]] TableLookup stream_delta(std::string_view id, std::string message_id,
                                           TableNumber sequence, ir::AssistantDeltaRef delta,
                                           std::string timestamp) {
        auto key = lookup(id);
        if (!key.outcome)
            return key;
        auto* record = &*current_->index.find(id)->second;
        auto admitted = fragment_admission(record);
        if (!admitted)
            return {admitted, {}};
        if (!delta || message_id.find_first_not_of(" \t\n\r\v\f") == message_id.npos ||
            message_id.find('\0') != message_id.npos || !sequence.value)
            return {{TableCode::schema, "invalid assistant delta identity"}, {}};
        ir::ConversationAnnotation selected;
        if constexpr (owned_stamp) {
            auto stamp = conversation_stamp(std::string(id), message_id,
                                            ir::ConversationAnnotation{transfer::move(timestamp)});
            if (!stamp.outcome)
                return {stamp.outcome, {}};
            if (stamp.payload)
                transfer::install(&selected, *std::exchange(stamp.payload, std::nullopt));
        } else if (!timestamp.empty())
            selected.emplace<std::string>(transfer::move(timestamp));
        auto same = record->draft && record->draft->message.message_id == message_id;
        if (!same) {
            if (sequence.value != 1)
                return {{TableCode::stale, "first assistant delta sequence changed"}, {}};
            ir::Message message;
            message.role = ir::Role::assistant;
            message.message_id.assign(transfer::move(message_id));
            message.semantic_kind.assign("assistant_reply");
            message.state = ir::State::in_progress;
            message.owner.committed_items.emplace<ir::ProviderItemReceipts>();
            transfer::install(&message.owner.conversation.timestamp, selected);
            // An item commitment for a tool cannot be the first fragment.
            if (auto* item = std::get_if<ir::AssistantItemCommit>(delta.get());
                item && item->tool_call_id)
                return {{TableCode::schema, "assistant item has no observed call"}, {}};
            append_delta(&message, &*delta.get());
            auto receipt = accept_fragment(record, transfer::move(message));
            if (!receipt.outcome)
                return receipt;
            auto* round = &*record->draft;
            index_delta(round, &*delta.get());
            round->delta_sequence = sequence.value;
            return receipt;
        }
        auto* round = &*record->draft;
        if (!round->delta_sequence ||
            round->delta_sequence == std::numeric_limits<std::uint64_t>::max() ||
            sequence.value != round->delta_sequence + 1 ||
            round->message.state != ir::State::in_progress)
            return {{TableCode::stale, "assistant delta sequence changed"}, {}};
        if (round->revision == std::numeric_limits<std::uint64_t>::max())
            return {{TableCode::exhausted, "turn revision exhausted"}, {}};
        auto const* old_timestamp = &round->message.owner.conversation.timestamp;
        if (*old_timestamp != selected)
            return {{TableCode::stale, "assistant delta timestamp changed"}, {}};
        if (auto* call = std::get_if<ir::ToolCall>(delta.get());
            call &&
            (round->calls.contains(call->call_id) || round->delta_calls.contains(call->call_id)))
            return {{TableCode::schema, "duplicate assistant delta call"}, {}};
        if (auto* item = std::get_if<ir::AssistantItemCommit>(delta.get());
            item && (round->delta_items.contains(item->item_id) ||
                     (item->tool_call_id && !round->delta_calls.contains(*item->tool_call_id))))
            return {{TableCode::schema, "invalid assistant delta item commitment"}, {}};
        if (!record->phase.dispatch<RoundMachine::Event::Update>())
            return {{TableCode::invalid, "illegal round update"}, {}};
        append_delta(&round->message, &*delta.get());
        index_delta(round, &*delta.get());
        round->delta_sequence = sequence.value;
        ++round->revision;
        round->snapshot.reset();
        ++epoch_;
        record->token = next_token_++;
        return {{}, {record->token}};
    }
    template <bool owned_stamp = false>
    [[nodiscard]] TableLookup stream_response(std::string_view id, ir::ResponseRef response,
                                              bool provisional, std::string timestamp) {
        auto key = lookup(id);
        if (!key.outcome)
            return key;
        auto* record = &*current_->index.find(id)->second;
        auto admitted = fragment_admission(record);
        if (!admitted)
            return {admitted, {}};
        if (!response || response->message.role != ir::Role::assistant)
            return {{TableCode::schema, "stream requires sealed assistant response"}, {}};
        auto value = response->message;
        auto has_calls =
            read_range::any(value.parts.begin(), value.parts.end(), [](ir::Part const* part) {
                return std::holds_alternative<ir::ToolCall>(*part);
            });
        if (value.semantic_kind.empty())
            value.semantic_kind.assign(has_calls ? "assistant_tool_call" : "assistant_reply");
        if (provisional && has_calls)
            value.state = ir::State::in_progress;
        if constexpr (owned_stamp) {
            auto stamp = conversation_stamp(std::string(id), value.message_id,
                                            ir::ConversationAnnotation{transfer::move(timestamp)});
            if (!stamp.outcome)
                return {stamp.outcome, {}};
            if (stamp.payload)
                transfer::install(&value.owner.conversation.timestamp,
                                  *std::exchange(stamp.payload, std::nullopt));
        } else if (!timestamp.empty())
            value.owner.conversation.timestamp.emplace<std::string>(transfer::move(timestamp));
        return accept_fragment(record, transfer::move(value));
    }

  private:
    static bool same_model_fields(ir::Json const* a, ir::Json const* b) {
        auto left = a->begin(), right = b->begin();
        for (;;) {
            while (left != a->end() && ir::history_local_field(left.key()))
                ++left;
            while (right != b->end() && ir::history_local_field(right.key()))
                ++right;
            if (left == a->end() || right == b->end())
                return left == a->end() && right == b->end();
            if (left.key() != right.key() ||
                !submission_detail::frozen_json_equal(&left.value(), &right.value()))
                return false;
            ++left;
            ++right;
        }
    }
    // A record replacement always gets a new history token. Only a proven
    // identical settled projection can keep its independently sealed batch.
    static void inherit_settled_projection(Record const* prior, Record* next) {
        if (prior->draft || prior->turn.state == TurnState::active ||
            prior->turn.state != next->turn.state ||
            !read_range::any(prior->projections.begin(), prior->projections.end(),
                             [token = prior->token](auto const* c) {
                                 return (*c)->projection && (*c)->token == token;
                             }))
            return;
        auto const* before = &prior->turn;
        auto const* after = &next->turn;
        auto old_context = before->metadata.find("prompt_context_state"),
             new_context = after->metadata.find("prompt_context_state");
        if ((old_context == before->metadata.end()) != (new_context == after->metadata.end()) ||
            (old_context != before->metadata.end() &&
             !submission_detail::frozen_json_equal(&*old_context, &*new_context)))
            return;
        if (before->messages != after->messages &&
            !std::ranges::equal(*before->messages, *after->messages, [](auto a, auto b) {
                return submission_detail::message_equal_with(
                    a, b, submission_detail::frozen_json_equal, same_model_fields,
                    submission_detail::MessageEquality::model);
            }))
            return;
        for (std::size_t i = 0; i < prior->projections.size(); ++i) {
            auto const* cache = &*prior->projections[i];
            if (!cache->projection || cache->token != prior->token)
                continue;
            next->projections[i].emplace(
                ProjectionCache{next->token, cache->projection, cache->ids, cache->facts});
        }
    }
    static void inherit_active_runs(Record const* prior, Record* next) {
        if (prior->turn.state != TurnState::active || next->turn.state != TurnState::active)
            return;
        auto const* before = &(prior->draft && prior->draft->snapshot ? *prior->draft->snapshot
                                                                      : prior->turn.messages);
        auto shared = next->turn.messages.shared_prefix(*before, next->turn.messages->size());
        for (std::size_t i = 0; i < prior->projections.size(); ++i) {
            auto const* source = &prior->projections[i]->runs;
            if (!*source)
                continue;
            auto const* runs = &**source;
            auto end =
                read_range::first(runs->begin(), runs->end(), [shared](ActiveRun const* run) {
                    return run->position > shared || run->count > shared - run->position;
                });
            if (end != runs->begin())
                next->projections[i].emplace(ProjectionCache{
                    .runs = end == runs->end() ? *source
                                               : flux_foundry::make_lite_ptr<ActiveRuns const>(
                                                     runs->begin(), end)});
        }
    }
    template <class Decode>
    [[nodiscard]] TablePrepared prepare_values(TableChange kind, std::size_t count, Decode decode) {
        if (!on_owner())
            return {{TableCode::wrong_owner, "foreign turn owner"}, {}, {}};
        if (kind != TableChange::append && kind != TableChange::replace &&
            kind != TableChange::replace_all)
            return {{TableCode::invalid, "unknown turn change"}, {}, {}};
        if (kind != TableChange::replace_all && count != 1)
            return {{TableCode::invalid, "single turn change requires one record"}, {}, {}};
        const auto max = std::numeric_limits<std::uint64_t>::max();
        if (!next_ticket_ || !next_token_ || epoch_ == max ||
            count - std::size_t(count != 0) > max - next_token_)
            return {{TableCode::exhausted, "turn identity exhausted"}, {}, {}};
        Data data;
        if (kind != TableChange::replace_all) {
            auto summary = summary_identity();
            if (!summary.outcome)
                return {summary.outcome, {}, {}};
            data.summary.refresh(transfer::move(summary).value);
        }
        std::vector<std::uint64_t> tokens;
        tokens.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            auto decoded = decode(i);
            if (std::holds_alternative<TableOutcome>(decoded))
                return {std::get<TableOutcome>(transfer::move(decoded)), {}, {}};
            auto value = std::get<DecodedTurn>(transfer::move(decoded));
            auto turn = std::exchange(value.value, {});
            if (data.index.contains(turn.id) ||
                (kind == TableChange::append && current_->index.contains(turn.id)))
                return {{TableCode::duplicate, "duplicate turn identity"}, {}, {}};
            auto previous = kind == TableChange::replace ? current_->index.find(turn.id)
                                                         : current_->index.end();
            if (kind == TableChange::replace && previous == current_->index.end())
                return {{TableCode::missing, "unknown replacement turn"}, {}, {}};
            auto token = next_token_ + tokens.size();
            data.records.push_back(Record{.token = token,
                                          .turn = transfer::move(turn),
                                          .phase = {},
                                          .draft = {},
                                          .protocol = std::exchange(value.protocol, {})});
            auto node = std::prev(data.records.end());
            auto preamble = data.prepare_last_preamble(&*current_);
            if (!preamble)
                return {preamble, {}, {}};

            index_record(&*node);
            if (previous != current_->index.end()) {
                inherit_settled_projection(&*previous->second, &*node);
                inherit_active_runs(&*previous->second, &*node);
            }
            for (auto alias = node->successful_tools.cbegin();
                 alias != node->successful_tools.cend(); ++alias)
                ++data.successes[*alias];
            if (kind == TableChange::replace) {
                if (data.summary.turn_id == node->turn.id)
                    data.summary.refresh(summary_in(&*node));
            } else if (data.summary.source_id.empty()) {
                auto summary = summary_in(&*node);
                if (!summary.source_id.empty())
                    data.summary.refresh(transfer::move(summary));
            }
            data.index.emplace(node->turn.id, node);
            tokens.push_back(token);
        }
        // Incremental publish merges prepared nodes. Grow buckets here, never
        // shrink them under another pending ticket. Full replacements swap maps.
        if (kind != TableChange::replace_all && !data.successes.empty()) {
            auto* live = &current_->successes;
            if (data.successes.size() > live->max_size() - live->size())
                return {{TableCode::limit, "tool success index capacity exhausted"}, {}, {}};
            const auto required = live->size() + data.successes.size();
            // Default load factor is 1. An empty table may have a single sentinel bucket.
            if (live->bucket_count() <= 1 || required > live->bucket_count())
                live->reserve(required);
        }
        auto ticket = next_ticket_++;
        next_token_ += tokens.size();
        pending_.try_emplace(ticket, Candidate{kind, epoch_, transfer::move(data), {}});
        return {{}, {ticket}, transfer::move(tokens)};
    }

    [[nodiscard]] TableToolPrepared prepare_owned_value(Turn next, ToolRollbackPin rollback,
                                                        bool include_refs, TableChange change) {
        std::optional<ToolReferencePin> references;
        if (include_refs) {
            auto refs = tool_reference_facts(next.id, *next.messages);
            if (std::holds_alternative<TableOutcome>(refs))
                return {std::get<TableOutcome>(transfer::move(refs))};
            references.emplace(std::get<ToolReferencePin>(transfer::move(refs)));
        }
        auto prepared = prepare_values(
            change, 1,
            ff_static::bind_once(
                [](Turn item, std::size_t) { return validate_turn(transfer::move(item)); },
                transfer::move(next)));
        if (!prepared.outcome)
            return {prepared.outcome};
        return {{},
                prepared.ticket,
                {prepared.tokens.front()},
                transfer::move(rollback),
                transfer::move(references).value_or(ToolReferencePin{})};
    }
    [[nodiscard]] TableToolPrepared prepare_owned_value(Turn next, ToolRollbackPin rollback,
                                                        bool include_refs) {
        return prepare_owned_value(transfer::move(next), transfer::move(rollback), include_refs,
                                   TableChange::replace);
    }

  public:
    // Legacy text anchors are owner metadata, not provider control. Select
    // the first visible durable user in physical history order and prepare
    // the exact metadata-only record replacement under the normal
    // Jacquard table publication contract. Nothing is published here.
    [[nodiscard]] TableContinuityAnchor prepare_continuity_anchor(ContinuityAnchorRequest input) {
        if (!on_owner())
            return {{{TableCode::wrong_owner, "foreign turn owner"}}};
        if (!input.valid || input.turn.empty() || input.source.empty() || !input.expected.value)
            return {{{TableCode::invalid, "invalid continuity anchor query"}}};
        auto summary = summary_identity();
        if (!summary.outcome)
            return {{summary.outcome}};
        auto const* observed = &summary.value;
        if (observed->turn_id != input.turn || observed->source_id != input.source ||
            observed->token != input.expected.value)
            return {{{TableCode::stale, "continuity source changed"}}};
        auto found = current_->index.find(observed->turn_id);
        if (found == current_->index.end())
            return {{{TableCode::schema, "missing continuity record"}}};
        auto const* record = &*found->second;
        if (record->draft || record->turn.state == TurnState::active ||
            observed->position >= record->turn.messages->size())
            return {{{TableCode::unsupported, "continuity anchor requires a closed summary"}}};
        auto const* seed = (*record->turn.messages)[observed->position];
        if (seed->replay && seed->replay->payload.contains("_pal_compaction"))
            return {{{TableCode::unsupported, "opaque continuity cannot bind a text anchor"}}};
        auto existing = record->turn.metadata.find("continuity_anchor");
        if (existing != record->turn.metadata.end() && !existing->is_null()) {
            if (!existing->is_string())
                return {{{TableCode::unsupported, "noncanonical continuity anchor"}}};
            auto anchor = existing->get<std::string>();
            if (!anchor.empty())
                return {{{}, {}, input.expected}, transfer::move(anchor)};
        }
        if (record->turn.revision == std::numeric_limits<std::uint64_t>::max())
            return {{{TableCode::exhausted, "continuity revision exhausted"}}};
        std::set<std::string, std::less<>> visible(input.visible.begin(), input.visible.end());
        std::string anchor;
        for (auto candidate = current_->records.cbegin(); candidate != current_->records.cend();
             ++candidate) {
            for (std::size_t i = 0; i < visible_extent(&*candidate); ++i) {
                auto const* message = visible_at(&*candidate, i);
                if (message->role == ir::Role::user &&
                    message->semantic_kind != "pal_prompt_context" &&
                    message->semantic_kind != "runtime_context_summary" &&
                    visible.contains(message->message_id)) {
                    anchor.assign(message->message_id);
                    break;
                }
            }
            if (!anchor.empty())
                break;
        }
        if (anchor.empty())
            anchor.assign("continuity:" + observed->source_id);
        auto next = record->turn;
        ++next.revision;
        wire_json::put(&next.metadata, "continuity_anchor", anchor);
        auto prepared = prepare_owned_value(transfer::move(next), {}, input.references);
        if (!prepared.outcome)
            return {transfer::move(prepared)};
        return {transfer::move(prepared), transfer::move(anchor)};
    }
    [[nodiscard]] TableContextPrepared prepare_opening(std::string_view id, OpeningInput input,
                                                       bool include_refs) {
        struct Opening {
            OpeningInput input;
            ir::Json metadata{};
            std::optional<ir::Message> body{};
            TableContextPrepared stage(TurnTable* owner, std::string_view id, bool include_refs) {
                auto const* registered = std::get_if<RegisteredOpening>(&input.source);
                if (registered && (!registered->body || registered->body->event_id != id))
                    return {{TableCode::stale, "registered opening belongs to a different input"}};
                auto key = owner->lookup(id);
                if (key.outcome) {
                    if (owner->current_->index.find(id)->second->turn.state != TurnState::active)
                        return {{TableCode::invalid, "L1 turn is already closed"}};
                    return {{}, {}, key.token, false, {}};
                }
                if (key.outcome.code != TableCode::missing)
                    return {key.outcome};
                if (id.find_first_not_of(" \t\r\n\v\f") == id.npos || id.find('\0') != id.npos ||
                    !ir::valid_utf8(id))
                    return {{TableCode::schema, "invalid opening identity"}};
                auto meta = ir::parse_json(input.turn_metadata);
                if (std::holds_alternative<ir::Error>(meta))
                    return {table_error(std::get<ir::Error>(transfer::move(meta)))};
                wire_json::replace(&metadata, std::get<ir::Json>(transfer::move(meta)));
                if (!metadata.is_object())
                    return {{TableCode::schema, "invalid opening metadata"}};
                std::vector<ir::Message> messages;
                auto const* policy = std::get_if<EffortPolicy>(&input.effort);
                auto const* update_payload = std::get_if<std::string>(&input.effort);
                if (!std::holds_alternative<std::monostate>(input.source)) {
                    auto value = registered ? read_ingress_message(registered->body->message.input)
                                            : read_ingress_message(std::get<IngressMessage>(
                                                  std::exchange(input.source, {})));
                    if (std::holds_alternative<ir::Error>(value))
                        return {table_error(std::get<ir::Error>(transfer::move(value)))};
                    auto* message = &body.emplace(std::get<ir::Message>(transfer::move(value)));
                    if (registered && registered->track_source)
                        input.timestamp.emplace(registered->body->message.created_at);
                    if (input.timestamp) {
                        if (!ir::valid_utf8(*input.timestamp))
                            return {{TableCode::schema, "invalid opening timestamp"}};
                        if (message->semantic_kind.empty())
                            message->semantic_kind.assign("user_request");
                        message->owner.conversation.origin.emplace<std::string>("user");
                        message->owner.conversation.timestamp.emplace<std::string>(
                            std::exchange(*input.timestamp, {}));
                    }
                    if (policy) {
                        auto route = lease::access::make_ro(std::as_const(policy->route));
                        auto retained = [owner, route](bool include_window) {
                            return owner->has_effort_update(route, include_window);
                        };
                        if (auto result =
                                plan_opening_effort(&*policy, owner->find_effort_pin(route),
                                                    retained, &metadata, message);
                            !result)
                            return {result};
                    } else if (!update_payload->empty()) {
                        auto update = ir::parse_json(*update_payload);
                        if (std::holds_alternative<ir::Error>(update))
                            return {table_error(std::get<ir::Error>(transfer::move(update)))};
                        auto data = std::get<ir::Json>(transfer::move(update));
                        if (!data.is_object())
                            return {{TableCode::schema, "invalid opening effort update"}};
                        wire_json::put(&message->metadata, "pal_effort_update",
                                       transfer::move(data));
                    }
                    messages.emplace_back(*std::exchange(body, std::nullopt));
                } else if (policy || !update_payload->empty())
                    return {{TableCode::schema, "effort update requires an opening message"}};
                for (auto item = input.handoffs.begin(); item != input.handoffs.end(); ++item) {
                    if (messages.empty() || item->id.empty() || item->text.empty())
                        return {{TableCode::schema, "invalid background handoff"}};
                    ir::Message context;
                    context.message_id.assign("background-result:" + item->id);
                    context.semantic_kind.assign("runtime_context");
                    context.parts.emplace_back(ir::Text{std::exchange(item->text, {})});
                    messages.emplace_back(transfer::move(context));
                }
                auto sealed = ir::NativeValues::seal_messages(transfer::move(messages));
                if (std::holds_alternative<ir::Error>(sealed))
                    return {table_error(std::get<ir::Error>(transfer::move(sealed)))};
                auto prepared = owner->prepare_owned_value(
                    {std::string(id), TurnState::active, 0, std::exchange(metadata, {}),
                     MessageSeries(std::get<ir::MessageBatch>(transfer::move(sealed)))},
                    {}, include_refs, TableChange::append);
                if (!prepared.outcome)
                    return {prepared.outcome};
                return {{},
                        prepared.ticket,
                        prepared.token,
                        true,
                        std::exchange(prepared.references, {})};
            }
        };
        return Opening{transfer::move(input)}.stage(this, id, include_refs);
    }
    [[nodiscard]] TablePrepared prepare(TableChange kind, TurnInputs inputs) {
        const auto count = inputs.payloads.size();
        return prepare_values(kind, count, [inputs = transfer::move(inputs)](std::size_t i) {
            return decode_turn(inputs.payloads[i]);
        });
    }

    // Only a fresh detached table may import a cold snapshot. No live turn or
    // continuation is installed by this operation. Reuse the existing exact
    // table prepare/publish transaction and its generated publication relation.
  private:
  public:
    [[nodiscard]] TableColdPrepared prepare_cold_records(TurnInputs inputs,
                                                         std::string repair_root) {
        return Restoration{transfer::move(inputs)}.stage(this, transfer::move(repair_root));
    }
    // Ordinary recovery joins the saved cut to the exact pending record
    // inventory. A refusal discards that candidate before it can publish.
  private:
    [[nodiscard]] TableColdSnapshotPrepared
    prepare_cold_snapshot_values(RestoredInputs inputs, std::string repair_root,
                                 std::optional<ir::Json> root) {
        Restoration restored{transfer::move(inputs)};
        auto prepared = restored.stage(this, transfer::move(repair_root));
        if (!prepared.outcome || !root)
            return {transfer::move(prepared), {}};
        auto candidate = pending_.find(prepared.ticket.value);
        if (candidate == pending_.end())
            return {{{TableCode::wrong_ticket, "cold history candidate missing"}}, {}};
        auto stamp = restored.prepare_restored_root_value(&candidate->second.data,
                                                          *transfer::move(root), true);
        if (!stamp.outcome || !stamp.stamp) {
            auto discarded = abort(prepared.ticket);
            if (!discarded)
                return {{discarded}, {}};
            return {{stamp.outcome ? TableOutcome{TableCode::invalid, "cold history stamp missing"}
                                   : stamp.outcome},
                    {}};
        }
        return {transfer::move(prepared), transfer::move(stamp).stamp};
    }

  public:
    [[nodiscard]] TableColdSnapshotPrepared
    prepare_cold_snapshot(TurnInputs inputs, std::string repair_root, std::string root_payload) {
        std::optional<ir::Json> root;
        if (!root_payload.empty()) {
            auto parsed = ir::parse_json(root_payload);
            if (std::holds_alternative<ir::Error>(parsed))
                return {{table_error(std::get<ir::Error>(transfer::move(parsed)))}, {}};
            root.emplace(std::get<ir::Json>(transfer::move(parsed)));
        }
        return prepare_cold_snapshot_values(transfer::move(inputs), transfer::move(repair_root),
                                            transfer::move(root));
    }
    // Bounded MessagePack has already been decoded by the persistence reader.
    // The table owns the detached values and uses the very same cold record
    // and cut validation as its explicit legacy text adapter.
    [[nodiscard]] TableColdSnapshotPrepared prepare_cold_snapshot_value(ir::Json payload,
                                                                        std::string repair_root) {
        if (!payload.is_array() || payload.size() != 2 || !payload[0].is_array())
            return {{{TableCode::schema, "invalid packed cold history inventory"}}, {}};
        std::optional<ir::Json> root;
        if (!payload[1].is_null())
            root.emplace(std::exchange(payload[1], {}));
        return prepare_cold_snapshot_values(std::exchange(payload[0], {}),
                                            transfer::move(repair_root), transfer::move(root));
    }

  private:
    using ContextMetadataResult = std::variant<ir::Json, TableOutcome>;
    using ContextMessageResult = std::variant<ir::Message, TableOutcome>;
    template <class ReadMetadata, class ReadMessage>
    [[nodiscard]] TableContextPrepared
    prepare_context_values(std::string_view id, ContextAppendKind kind, std::size_t authored_count,
                           std::optional<std::uint64_t> expected_revision,
                           std::string_view coverage_namespace, std::string_view timestamp,
                           bool include_refs, ReadMetadata read_metadata, ReadMessage read_message,
                           bool replay_interjection) {
        auto key = lookup(id);
        if (!key.outcome)
            return {key.outcome};
        auto* record = &*current_->index.find(id)->second;
        if (record->turn.state != TurnState::active ||
            record->phase.open() != record->draft.has_value())
            return {{TableCode::invalid, "context requires an active coherent turn"}};
        auto revision = record->draft ? record->draft->revision : record->turn.revision;
        bool keep_prompt_state = kind == ContextAppendKind::prompt_keep_state;
        if (keep_prompt_state) {
            if (authored_count != 1)
                return {{TableCode::invalid, "expected one scoped prompt record"}};
            kind = ContextAppendKind::prompt;
        }
        if (kind != ContextAppendKind::user && kind != ContextAppendKind::user_batch &&
            kind != ContextAppendKind::prompt)
            return {{TableCode::invalid, "unknown context append kind"}};
        if (expected_revision && *expected_revision != revision)
            return {{TableCode::stale, "context source snapshot changed"}};
        if ((kind == ContextAppendKind::user &&
             (authored_count != 1 || expected_revision || !coverage_namespace.empty())) ||
            (kind == ContextAppendKind::prompt &&
             (!expected_revision || !coverage_namespace.empty())) ||
            (kind != ContextAppendKind::user && !timestamp.empty()))
            return {{TableCode::invalid, "invalid context append contract"}};
        auto input = read_metadata();
        if (std::holds_alternative<TableOutcome>(input))
            return {std::get<TableOutcome>(transfer::move(input))};
        auto authored = std::get<ir::Json>(transfer::move(input));
        if (keep_prompt_state) {
            auto old = record->turn.metadata.find("prompt_context_state");
            if (!authored.is_null() || (old != record->turn.metadata.end() && !old->is_object()))
                return {{TableCode::schema, "invalid retained prompt state"}};
        }
        if ((kind == ContextAppendKind::prompt && !keep_prompt_state && !authored.is_object()) ||
            (kind != ContextAppendKind::prompt && !authored.is_null() && !authored.is_object()) ||
            ((kind == ContextAppendKind::user ||
              (kind == ContextAppendKind::user_batch && coverage_namespace.empty())) &&
             !authored.is_null()))
            return {{TableCode::schema, "invalid context metadata"}};
        // An unchanged planner receipt must not inspect or copy the active
        // message vector or allocate a detached publication.
        if (kind == ContextAppendKind::prompt && !authored_count) {
            auto old = record->turn.metadata.find("prompt_context_state");
            if (old != record->turn.metadata.end() &&
                submission_detail::json_equal(&*old, &authored))
                return {{}, {}, key.token, false, {}};
        }
        struct Found {
            std::size_t position, count;
        };
        std::map<std::string, Found, std::less<>> identities;
        std::size_t calls = 0, results = 0;
        auto base = visible_extent(record);
        visit_visible(record, [identities = &identities, calls = &calls, results = &results](
                                  ir::Message const* message, std::size_t position) {
            auto [found, inserted] =
                identities->try_emplace(message->message_id, Found{position, 1});
            if (!inserted) {
                found->second.position = position;
                ++found->second.count;
            }
            for (auto part_it = (message->parts).begin(); part_it != (message->parts).end();
                 ++part_it) {
                auto* part = &*part_it;
                *calls += std::holds_alternative<ir::ToolCall>(*part);
                *results += std::holds_alternative<ir::ToolResult>(*part);
            }
        });
        if (kind == ContextAppendKind::user_batch && !coverage_namespace.empty() &&
            calls != results)
            return {{TableCode::schema, "context requires a closed tool batch"}};
        std::vector<ir::Message> additions;
        additions.reserve(authored_count);
        for (std::size_t i = 0; i < authored_count; ++i) {
            auto input_message = read_message(i);
            if (std::holds_alternative<TableOutcome>(input_message))
                return {std::get<TableOutcome>(transfer::move(input_message))};
            auto message = std::get<ir::Message>(transfer::move(input_message));
            if (kind == ContextAppendKind::prompt) {
                if (message.semantic_kind != "pal_prompt_context" ||
                    (message.role != ir::Role::user && message.role != ir::Role::developer))
                    return {{TableCode::schema, "invalid prompt context record"}};
            } else if (message.role != ir::Role::user)
                return {{TableCode::schema, "only user messages can use append_user_once"}};
            auto found = identities.find(message.message_id);
            if (kind == ContextAppendKind::user) {
                if (record->turn.conversation.tracked()) {
                    message.owner.conversation.origin.template emplace<std::string>("user");
                    if (!ir::conversation_truthy(&message.owner.conversation.timestamp)) {
                        // A public append timestamp is generated once. On an interjection
                        // retry compare against its original timestamp and all actual input.
                        std::string stamp(timestamp);
                        if (replay_interjection && found != identities.end()) {
                            auto const* original = &visible_at(record, found->second.position)
                                                        ->owner.conversation.timestamp;
                            if (auto text = std::get_if<std::string>(original))
                                stamp.assign(*text);
                        }
                        message.owner.conversation.timestamp.template emplace<std::string>(
                            transfer::move(stamp));
                    }
                }
            }
            if (found != identities.end()) {
                auto position = found->second.position;
                auto const* prior =
                    position < base ? visible_at(record, position) : &additions[position - base];
                if (kind != ContextAppendKind::prompt && found->second.count != 1)
                    return {{TableCode::schema, "user message id is duplicated in L1"}};
                if (!submission_detail::message_equal(prior, &message))
                    return {{TableCode::schema, "context identity reused with different content"}};
                continue;
            }
            identities.emplace(message.message_id, Found{base + additions.size(), 1});
            additions.push_back(transfer::move(message));
        }
        auto metadata = record->turn.metadata;
        std::uint64_t advance = additions.size();
        if (kind == ContextAppendKind::prompt) {
            if (!keep_prompt_state)
                wire_json::put(&metadata, "prompt_context_state", transfer::move(authored));
            else if (!metadata.contains("prompt_context_state"))
                wire_json::put(&metadata, "prompt_context_state", ir::Json::object());
            if (additions.empty() &&
                submission_detail::json_equal(&metadata, &record->turn.metadata))
                return {{}, {}, key.token, false, {}};
            if (calls != results)
                return {{TableCode::schema, "context requires a closed tool batch"}};
            advance = 1;
        } else if (!coverage_namespace.empty()) {
            auto known = metadata.find("observation_coverage");
            if (known != metadata.end() && !known->is_object())
                return {{TableCode::schema, "invalid observation coverage"}};
            auto old = known == metadata.end()
                           ? ir::Json(nullptr)
                           : known->value(coverage_namespace, ir::Json(nullptr));
            if (!submission_detail::json_equal(&old, &authored)) {
                if (known == metadata.end())
                    wire_json::put(&metadata, "observation_coverage", ir::Json::object());
                wire_json::put(&metadata["observation_coverage"], std::string(coverage_namespace),
                               transfer::move(authored));
                if (advance == std::numeric_limits<std::uint64_t>::max())
                    return {{TableCode::exhausted, "turn revision exhausted"}};
                ++advance;
            }
        }
        if (!advance)
            return {{}, {}, key.token, false, {}};
        if (advance > std::numeric_limits<std::uint64_t>::max() - revision)
            return {{TableCode::exhausted, "turn revision exhausted"}};
        if (auto admitted = fragment_admission(record); !admitted)
            return {admitted};
        auto visible = visible_series(record);
        if (std::holds_alternative<TableOutcome>(visible))
            return {std::get<TableOutcome>(transfer::move(visible))};
        auto sealed =
            std::get<MessageSeries>(visible).append_to_prefix(base, transfer::move(additions));
        if (std::holds_alternative<ir::Error>(sealed))
            return {table_error(std::get<ir::Error>(transfer::move(sealed)))};
        auto prepared = prepare_owned_value(
            {std::string(id), TurnState::active, revision + advance, transfer::move(metadata),
             std::get<MessageSeries>(transfer::move(sealed)), record->turn.conversation},
            {}, include_refs);
        if (!prepared.outcome)
            return {prepared.outcome};
        return {{}, prepared.ticket, prepared.token, true, std::exchange(prepared.references, {})};
    }

  public:
    [[nodiscard]] TableContextPrepared prepare_context(std::string_view id, ContextAppend input,
                                                       bool include_refs) {
        return prepare_context_values(
            id, input.kind, input.inputs.payloads.size(), input.expected_revision,
            input.coverage_namespace, input.timestamp, include_refs,
            [kind = input.kind,
             metadata = std::string_view(input.metadata_payload)]() -> ContextMetadataResult {
                if (kind == ContextAppendKind::prompt_keep_state) {
                    if (!metadata.empty())
                        return TableOutcome{TableCode::schema, "unexpected authored prompt state"};
                    return ir::Json(nullptr);
                }
                auto payload = ir::parse_json(metadata);
                if (std::holds_alternative<ir::Error>(payload))
                    return table_error(std::get<ir::Error>(transfer::move(payload)));
                return std::get<ir::Json>(transfer::move(payload));
            },
            [payloads = std::span(input.inputs.payloads)](std::size_t i) -> ContextMessageResult {
                auto parsed = ir::parse_json(payloads[i]);
                if (std::holds_alternative<ir::Error>(parsed))
                    return table_error(std::get<ir::Error>(transfer::move(parsed)));
                auto decoded = ir::decode_message(std::get<ir::Json>(transfer::move(parsed)));
                if (std::holds_alternative<ir::Error>(decoded))
                    return table_error(std::get<ir::Error>(transfer::move(decoded)));
                return std::get<ir::Message>(transfer::move(decoded));
            },
            false);
    }
    [[nodiscard]] TableContextPrepared
    prepare_interjection(std::string_view id, InterjectionAppend input, bool include_refs) {
        if (input.opening_turn && *input.opening_turn != id)
            return {{TableCode::stale, "interjection belongs to another turn"}};
        return prepare_context_values(
            id, ContextAppendKind::user, 1, {}, {}, input.timestamp, include_refs,
            []() -> ContextMetadataResult { return ir::Json(nullptr); },
            ff_static::bind_once(
                [track = input.track_sources](auto members, std::size_t) -> ContextMessageResult {
                    auto merged = merge_interjection(transfer::move(members), track);
                    if (std::holds_alternative<ir::Error>(merged))
                        return table_error(std::get<ir::Error>(transfer::move(merged)));
                    return std::get<ir::Message>(transfer::move(merged));
                },
                std::exchange(input.members, {})),
            true);
    }
    [[nodiscard]] TableContextPrepared
    prepare_tool_contexts(std::string_view id, ToolContexts input, bool include_refs) {
        auto key = lookup(id);
        if (!key.outcome)
            return {key.outcome};
        auto const* record = &*current_->index.find(id)->second;
        if (record->turn.state != TurnState::active || record->draft || record->phase.open() ||
            !input.accepted || input.accepted->message.role != ir::Role::assistant ||
            input.accepted->message.state != ir::State::complete || !input.accepted->message.replay)
            return {{TableCode::invalid, "tool context requires a closed accepted batch"}};
        auto const* messages = record->turn.messages.view();
        std::size_t assistant = messages->size();
        while (assistant && (*messages)[assistant - 1]->role != ir::Role::assistant)
            --assistant;
        if (!assistant ||
            (*messages)[assistant - 1]->message_id != input.accepted->message.message_id)
            return {{TableCode::stale, "tool context accepted response changed"}};
        auto const* source_parts = &((*messages)[assistant - 1]->parts);
        std::vector<std::size_t> calls;
        calls.reserve(input.groups.size());
        for (std::size_t i = 0; i < source_parts->size(); ++i)
            if (std::holds_alternative<ir::ToolCall>((*source_parts)[i]))
                calls.push_back(i);
        if (calls.empty() || calls.size() != input.groups.size())
            return {{TableCode::schema, "tool context group count changed"}};
        auto matches = [source_parts, calls = std::span(calls)](
                           std::size_t index, std::string_view call_id, std::string_view name) {
            if (index >= calls.size())
                return false;
            auto const* call = &std::get<ir::ToolCall>((*source_parts)[calls[index]]);
            return call->call_id == call_id && call->name == name;
        };
        std::size_t accepted_count = 0;
        for (auto part = (input.accepted->message.parts).begin();
             part != (input.accepted->message.parts).end(); ++part)
            if (auto* call = std::get_if<ir::ToolCall>(&*part)) {
                if (!matches(accepted_count, call->call_id, call->name))
                    return {{TableCode::stale, "tool context accepted call changed"}};
                ++accepted_count;
            }
        if (accepted_count != calls.size())
            return {{TableCode::stale, "tool context accepted call count changed"}};
        std::size_t result_count = 0;
        for (auto i = assistant; i < messages->size(); ++i)
            for (auto part = ((*messages)[i]->parts).begin(); part != ((*messages)[i]->parts).end();
                 ++part)
                if (auto* result = std::get_if<ir::ToolResult>(&*part)) {
                    if (!matches(result_count, result->call_id, result->name))
                        return {{TableCode::schema, "tool context result order changed"}};
                    ++result_count;
                }
        if (result_count != calls.size())
            return {{TableCode::schema, "tool context batch not complete"}};
        std::size_t count = 0;
        for (auto group = input.groups.cbegin(); group != input.groups.cend(); ++group) {
            if (group->size() > std::numeric_limits<std::size_t>::max() - count)
                return {{TableCode::exhausted, "tool context count exhausted"}};
            count += group->size();
        }
        struct Authored {
            decltype(source_parts) parts;
            std::vector<std::size_t> calls;
            ToolContexts input;
            std::size_t group{};
            std::size_t position{};
            ContextMessageResult operator()(std::size_t) {
                while (group < input.groups.size() && position == input.groups[group].size()) {
                    ++group;
                    position = 0;
                }
                if (group == input.groups.size())
                    return TableOutcome{TableCode::schema, "tool context count changed"};
                auto const* source = &std::get<ir::ToolCall>((*parts)[calls[group]]);
                auto* body = &input.groups[group][position];
                if (!prompt_context::trim_extent(body->content).second ||
                    !prompt_context::trim_extent(body->semantic_kind).second)
                    return TableOutcome{TableCode::schema, "empty authored tool context"};
                auto parsed = ir::parse_json(body->metadata_payload);
                if (std::holds_alternative<ir::Error>(parsed))
                    return table_error(std::get<ir::Error>(transfer::move(parsed)));
                auto metadata = std::get<ir::Json>(transfer::move(parsed));
                if (!metadata.is_object())
                    return TableOutcome{TableCode::schema,
                                        "tool context metadata must be an object"};
                // The actual accepted source supplies these identities; the
                // body cannot override them with arbitrary satellites.
                metadata.erase("source_tool_call_id");
                metadata.erase("source_tool_name");
                ir::Message message;
                message.role = ir::Role::user;
                message.message_id.assign("tool-context:" + source->call_id + ':' +
                                          std::to_string(position++));
                message.semantic_kind.assign(std::exchange(body->semantic_kind, {}));
                wire_json::replace(&message.metadata, transfer::move(metadata));
                message.owner.context.fields.push_back(
                    {ir::ContextField::source_call, source->call_id});
                message.owner.context.fields.push_back(
                    {ir::ContextField::source_name, source->name});
                message.parts.reserve(1 + body->artifacts.size());
                message.parts.emplace_back(ir::Text{std::exchange(body->content, {})});
                for (auto it = body->artifacts.begin(); it != body->artifacts.end(); ++it)
                    if (!prompt_context::trim_extent(*it).second ||
                        std::find(body->artifacts.begin(), it, *it) != it)
                        return TableOutcome{TableCode::schema,
                                            "invalid authored tool context artifact"};
                for (auto artifact = body->artifacts.begin(); artifact != body->artifacts.end();
                     ++artifact)
                    message.parts.emplace_back(
                        ir::ArtifactRef{std::exchange(*artifact, {}), {}, {}, {}, {}, {}});
                return message;
            }
        };
        // Feed one authored message at a time into the existing reserved
        // context mutation; avoid a second temporary message vector.
        return prepare_context_values(
            id, ContextAppendKind::user_batch, count, record->turn.revision, {}, {}, include_refs,
            []() -> ContextMetadataResult { return ir::Json(nullptr); },
            Authored{source_parts, transfer::move(calls), transfer::move(input)}, false);
    }
    [[nodiscard]] TablePromptPlanPrepared
    prepare_prompt_plan(std::string_view id, PromptPlanInput input, bool include_refs) {
        auto key = lookup(id);
        if (!key.outcome)
            return {key.outcome};
        auto* record = &*current_->index.find(id)->second;
        if (record->turn.state != TurnState::active ||
            record->phase.open() != record->draft.has_value())
            return {{TableCode::invalid, "context requires an active coherent turn"}};
        ensure_active_view(record);
        if (record->active_view->code != visibility::Code::ok)
            return {{TableCode::schema, "invalid active visibility metadata"}};
        if (!record->prompt_index)
            record->prompt_index.emplace(prompt_context::active_index(&*record->active_view));
        auto raw = visible_series(record);
        if (std::holds_alternative<TableOutcome>(raw))
            return {std::get<TableOutcome>(transfer::move(raw))};
        auto messages = std::get<MessageSeries>(transfer::move(raw));
        auto pinned = input.request.epoch.empty() ? current_->preambles.end()
                                                  : current_->preambles.find(input.request.epoch);
        if (input.legacy && pinned == current_->preambles.end()) {
            auto const* source = &*input.legacy;
            if (!source->token)
                return {{TableCode::invalid, "empty legacy preamble token"}};
            struct LegacyRead {
                TableOutcome outcome{};
                ir::Json stable{};
            };
            auto read = visit_legacy_prefix<LegacyRead>(
                source->incarnation, source->generation, source->token,
                [](Record const* selected, ir::Json const* stable) -> LegacyRead {
                    if (!selected->legacy_canonical)
                        return {
                            {TableCode::schema, "legacy preamble requires compatibility decoding"}};
                    return {{}, *stable};
                });
            if (!read.outcome)
                return {read.outcome};
            wire_json::replace(&input.request.stable, transfer::move(read).stable);
        } else if (pinned == current_->preambles.end()) {
            if (std::holds_alternative<ir::MessageBatch>(input.stable_payload)) {
                auto typed = std::get<ir::MessageBatch>(std::exchange(input.stable_payload, {}));
                if (!typed)
                    return {{TableCode::plan, "missing authored stable instruction pin"}};
                wire_json::replace(&input.request.stable, ir::Json::array());
                for (auto message_it = typed->begin(); message_it != typed->end(); ++message_it) {
                    auto* message = &*message_it;
                    if (message->role != ir::Role::system && message->role != ir::Role::developer)
                        return {{TableCode::plan, "non-instruction in authored stable pin"}};
                    auto encoded = ir::encode_message(message);
                    if (std::holds_alternative<ir::Error>(encoded))
                        return {table_error(std::get<ir::Error>(transfer::move(encoded)))};
                    input.request.stable.push_back(std::get<ir::Json>(transfer::move(encoded)));
                }
            } else {
                auto stable = ir::parse_json(std::get<std::string>(input.stable_payload));
                if (std::holds_alternative<ir::Error>(stable))
                    return {table_error(std::get<ir::Error>(transfer::move(stable)))};
                wire_json::replace(&input.request.stable,
                                   std::get<ir::Json>(transfer::move(stable)));
                if (!input.request.stable.is_array())
                    return {{TableCode::plan, "invalid authored stable instruction list"}};
            }
        }
        auto observe_settled =
            [this, id, settled = std::exchange(input.settled, {}),
             portable_evidence = std::exchange(input.portable_evidence, {})](
                prompt_context::ChecklistView* view) -> std::optional<prompt_context::Failure> {
            for (auto pin = settled.cbegin(); pin != settled.cend(); ++pin)
                if (pin->owner != owner_ || !pin->value || !pin->checklist ||
                    pin->value->state == TurnState::active)
                    return prompt_context::Failure{"invalid settled context evidence pin"};
            bool cacheable = !settled.empty() && portable_evidence.payloads.empty();
            bool cached = cacheable && settled_checklist_ && settled_checklist_->active_id == id &&
                          settled_checklist_->records.size() == settled.size();
            if (cached)
                for (std::size_t i = 0; i < settled.size(); ++i)
                    if (settled_checklist_->records[i] != settled[i].checklist) {
                        cached = false;
                        break;
                    }
            if (cached) {
                view->restore(&settled_checklist_->view);
                return {};
            }
            for (auto pin = settled.cbegin(); pin != settled.cend(); ++pin) {
                for (auto position : *pin->checklist) {
                    if (position >= pin->value->messages->size())
                        return prompt_context::Failure{"invalid settled context evidence position"};
                    view->observe((*pin->value->messages)[position], id);
                }
            }
            if (cacheable) {
                SettledChecklistCache next{std::string(id), {}, *view};
                next.records.reserve(settled.size());
                for (auto pin = settled.cbegin(); pin != settled.cend(); ++pin)
                    next.records.emplace_back(pin->checklist);
                settled_checklist_.emplace(transfer::move(next));
            } else
                settled_checklist_.reset();
            for (auto payload = portable_evidence.payloads.cbegin();
                 payload != portable_evidence.payloads.cend(); ++payload) {
                auto parsed = ir::parse_json(*payload);
                if (std::holds_alternative<ir::Error>(parsed))
                    return prompt_context::Failure{
                        std::get<ir::Error>(transfer::move(parsed)).diagnostic};
                auto decoded = ir::decode_message(std::get<ir::Json>(transfer::move(parsed)));
                if (std::holds_alternative<ir::Error>(decoded))
                    return prompt_context::Failure{
                        std::get<ir::Error>(transfer::move(decoded)).diagnostic};
                view->observe(&(std::get<ir::Message>(decoded)), id);
            }
            return {};
        };
        bool frozen_epoch = !input.request.epoch.empty();
        auto planned = prompt_context::PlanBuilder{}.prepare(
            id, &record->turn.metadata, transfer::move(messages), &*record->prompt_index,
            std::exchange(input.request, {}),
            pinned == current_->preambles.end() ? nullptr : &pinned->second.value->stable,
            pinned == current_->preambles.end() ? nullptr : &pinned->second.value->sources,
            transfer::move(observe_settled));
        if (std::holds_alternative<prompt_context::Failure>(planned))
            return {{TableCode::plan,
                     std::get<prompt_context::Failure>(transfer::move(planned)).diagnostic}};
        if (std::holds_alternative<prompt_context::Unchanged>(planned))
            return {{}, {{}, {}, key.token, false, {}}, {}};
        auto plan = std::get<prompt_context::Plan>(transfer::move(planned));
        auto frozen = frozen_epoch ? std::string{} : plan.state["stable"].dump();
        struct PlannedMetadata {
            ir::Json state;
            ContextMetadataResult operator()() {
                return std::exchange(state, {});
            }
        };
        auto revision = record->draft ? record->draft->revision : record->turn.revision;
        auto additions = std::exchange(plan.additions, {});
        const auto count = additions.size();
        auto mutation = prepare_context_values(
            id, ContextAppendKind::prompt, count, revision, {}, {}, include_refs,
            PlannedMetadata{std::exchange(plan.state, {})},
            [rows = std::span(additions)](std::size_t i) -> ContextMessageResult {
                return std::exchange(rows[i], {});
            },
            false);
        if (!mutation.outcome)
            return {mutation.outcome};
        return {{}, transfer::move(mutation), transfer::move(frozen)};
    }

  private:
    [[nodiscard]] TableRecordPrepared prepare_record_value(Turn next, RecordRollbackPin rollback,
                                                           bool include_refs) {
        auto prepared = prepare_owned_value(transfer::move(next), {}, include_refs);
        if (!prepared.outcome)
            return {prepared.outcome};
        return {{},   prepared.ticket,          prepared.token,
                true, transfer::move(rollback), std::exchange(prepared.references, {})};
    }
    [[nodiscard]] static std::variant<std::string, TableOutcome> closure_identity() {
        std::array<unsigned char, 16> bytes{};
        if (RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1)
            return TableOutcome{TableCode::invalid, "closure identity generation failed"};
        bytes[6] = (bytes[6] & 0x0f) | 0x40;
        bytes[8] = (bytes[8] & 0x3f) | 0x80;
        constexpr char hex[] = "0123456789abcdef";
        std::string id;
        id.reserve(36);
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            if (i == 4 || i == 6 || i == 8 || i == 10)
                id += '-';
            id += hex[bytes[i] >> 4];
            id += hex[bytes[i] & 15];
        }
        return id;
    }
    [[nodiscard]] static ContextMessageResult make_closure() {
        auto id = closure_identity();
        if (std::holds_alternative<TableOutcome>(id))
            return std::get<TableOutcome>(transfer::move(id));
        ir::Message message;
        message.role = ir::Role::assistant;
        message.message_id.assign(std::get<std::string>(transfer::move(id)));
        message.semantic_kind.assign("runtime_generated_closure");
        message.parts.emplace_back(
            ir::Text{"Tool interaction closed without a further assistant reply."});
        message.owner.context.fields.push_back({ir::ContextField::authored, true});
        return message;
    }
    [[nodiscard]] TableRecordPrepared prepare_discard(Record* record, DiscardAction action,
                                                      bool include_refs) {
        auto id = prompt_context::strip(action.message_id);
        if (id.empty()) {
            if (action.if_present)
                return {{}, {}, {record->token}, false};
            return {{TableCode::schema, "assistant message id is required"}};
        }
        bool present = false;
        std::size_t count = 0, target = 0;
        std::set<std::string_view> calls, results;
        visit_visible(record, [count = &count, present = &present, target = &target, calls = &calls,
                               results = &results, action = &action,
                               id](ir::Message const* message, std::size_t position) {
            *present |=
                message->role == ir::Role::assistant && message->message_id == action->message_id;
            if (message->role == ir::Role::assistant && message->message_id == id) {
                ++*count;
                *target = position;
                for (auto part = (message->parts).begin(); part != (message->parts).end(); ++part)
                    if (auto* call = std::get_if<ir::ToolCall>(&*part))
                        calls->insert(call->call_id);
            }
            for (auto part = (message->parts).begin(); part != (message->parts).end(); ++part)
                if (auto* result = std::get_if<ir::ToolResult>(&*part))
                    results->insert(result->call_id);
        });
        if (action.if_present && !present)
            return {{}, {}, {record->token}, false};
        if (count != 1)
            return {
                {TableCode::schema, "assistant message id must identify exactly one L1 message"}};
        if (std::any_of(calls.begin(), calls.end(),
                        [results = &results](auto call) { return results->contains(call); }))
            return {
                {TableCode::schema, "cannot discard assistant response with consumed tool calls"}};
        if (auto allowed = fragment_admission(record); !allowed)
            return {allowed};
        auto revision = record->draft ? record->draft->revision : record->turn.revision;
        if (revision == std::numeric_limits<std::uint64_t>::max())
            return {{TableCode::exhausted, "turn revision exhausted"}};
        MessageSeries batch;
        if (record->draft && target == record->draft->prefix_count &&
            target == record->turn.messages->size()) {
            // Revoking an appended live draft restores the already sealed base.
            batch.publish(record->turn.messages);
        } else {
            auto visible = visible_series(record);
            if (std::holds_alternative<TableOutcome>(visible))
                return {std::get<TableOutcome>(transfer::move(visible))};
            auto const* source = &std::get<MessageSeries>(visible);
            MessageSeries::Builder builder;
            if (auto error = builder.append_range(*source, 0, target))
                return {table_error(*error)};
            if (auto error = builder.append_range(*source, target + 1, (*source)->size()))
                return {table_error(*error)};
            batch.publish(transfer::move(builder).finish());
        }
        return prepare_record_value({record->turn.id, TurnState::active, revision + 1,
                                     record->turn.metadata, transfer::move(batch),
                                     record->turn.conversation},
                                    {}, include_refs);
    }
    [[nodiscard]] TableRecordPrepared prepare_reply(Record* record, ReplyAction action,
                                                    bool include_refs) {
        if (action.text.empty() || !record->turn.conversation.tracked())
            return {{}, {}, {record->token}, false};
        std::string source;
        for (auto n = visible_extent(record); n > 0; --n) {
            auto const* message = visible_at(record, n - 1);
            if (message->role == ir::Role::assistant) {
                source.assign(message->message_id);
                break;
            }
        }
        if (source.empty() && visible_extent(record))
            source.assign(visible_at(record, 0)->message_id);
        auto conversation = record->turn.conversation;
        if (conversation.replies.index() == 0)
            conversation.replies.emplace<ConversationReplies>();
        auto* replies = std::get_if<ConversationReplies>(&conversation.replies);
        if (!replies)
            return {{TableCode::schema, "invalid conversation reply ledger"}};
        if (!replies->empty()) {
            auto const* prior = &replies->back();
            if (auto* typed = std::get_if<ConversationReply>(prior)) {
                if (typed->source == source && typed->text == action.text)
                    return {{}, {}, {record->token}, false};
            } else {
                auto const* old = &std::get<ir::Json>(*prior);
                if (!old->is_object() || !old->contains("source_message_id") ||
                    !old->contains("text"))
                    return {{TableCode::schema, "invalid conversation reply record"}};
                if ((*old)["source_message_id"] == source && (*old)["text"] == action.text)
                    return {{}, {}, {record->token}, false};
            }
        }
        if (auto allowed = fragment_admission(record); !allowed)
            return {allowed};
        auto revision = record->draft ? record->draft->revision : record->turn.revision;
        if (revision == std::numeric_limits<std::uint64_t>::max())
            return {{TableCode::exhausted, "turn revision exhausted"}};
        replies->emplace_back(
            ConversationReply{"reply:" + record->turn.id + ":" + std::to_string(replies->size()),
                              transfer::move(source), std::exchange(action.text, {}),
                              std::exchange(action.timestamp, {}), action.partial});
        auto raw = visible_series(record);
        if (std::holds_alternative<TableOutcome>(raw))
            return {std::get<TableOutcome>(transfer::move(raw))};
        // Metadata-only publication pins the existing immutable message batch.
        return prepare_record_value(
            {record->turn.id, TurnState::active, revision + 1, record->turn.metadata,
             std::get<MessageSeries>(transfer::move(raw)), transfer::move(conversation)},
            {}, include_refs);
    }
    [[nodiscard]] TableRecordPrepared prepare_close(Record* record, CloseAction action,
                                                    bool include_refs) {
        if (action.kind != CloseKind::settle && action.kind != CloseKind::interrupt &&
            action.kind != CloseKind::abort)
            return {{TableCode::invalid, "unknown turn closure kind"}};
        bool settled = action.kind == CloseKind::settle;
        if ((settled && (!action.contexts.payloads.empty() || action.filter_committed ||
                         !action.reason.empty())) ||
            (!settled && action.keep_prefix))
            return {{TableCode::invalid, "invalid turn closure contract"}};
        if (auto allowed = fragment_admission(record); !allowed)
            return {allowed};
        auto revision = record->draft ? record->draft->revision : record->turn.revision;
        if (revision == std::numeric_limits<std::uint64_t>::max())
            return {{TableCode::exhausted, "turn revision exhausted"}};
        if (settled && !closed_at(record, visible_extent(record)))
            return {{TableCode::schema, "cannot settle L1 turn with unresolved tool calls"}};
        auto raw = visible_series(record);
        if (std::holds_alternative<TableOutcome>(raw))
            return {std::get<TableOutcome>(transfer::move(raw))};
        auto batch = std::get<MessageSeries>(transfer::move(raw));
        auto metadata = record->turn.metadata;
        auto rollback =
            action.capture_rollback
                ? RecordRollbackPin{flux_foundry::make_lite_ptr<RecordRollbackProof const>(
                                        RecordRollbackProof{table_id_,
                                                            next_token_,
                                                            {record->turn.id, TurnState::active,
                                                             revision, record->turn.metadata, batch,
                                                             record->turn.conversation}}),
                                    owner_}
                : RecordRollbackPin{};
        if (settled) {
            auto frozen = static_cast<std::size_t>(
                std::min<std::uint64_t>(action.keep_prefix, batch->size()));
            bool rewrite = (!batch->empty() && batch->back()->role == ir::Role::tool) ||
                           (complete_extent(record) < batch->size() &&
                            std::ranges::any_of(batch->from(frozen), batch->end(),
                                                [](ir::Message const* message) {
                                                    return message->state != ir::State::complete;
                                                }));
            if (rewrite) {
                MessageSeries::Builder builder;
                builder.reserve(batch->leaf_count() + 1);
                auto first = std::size_t{0};
                for (auto i = frozen; i < batch->size(); ++i) {
                    auto const* old = (*batch)[i];
                    if (old->state == ir::State::complete)
                        continue;
                    if (auto error = builder.append_range(batch, first, i))
                        return {table_error(*error)};
                    auto changed = *old;
                    changed.state = ir::State::complete;
                    std::vector<ir::Message> one;
                    one.push_back(transfer::move(changed));
                    if (auto error = builder.append(transfer::move(one)))
                        return {table_error(*error)};
                    first = i + 1;
                }
                if (auto error = builder.append_range(batch, first, batch->size()))
                    return {table_error(*error)};
                std::vector<ir::Message> closure;
                if (!batch->empty() && batch->back()->role == ir::Role::tool) {
                    auto result = make_closure();
                    if (std::holds_alternative<TableOutcome>(result))
                        return {std::get<TableOutcome>(transfer::move(result))};
                    closure.push_back(std::get<ir::Message>(transfer::move(result)));
                }
                if (auto error = builder.append(transfer::move(closure)))
                    return {table_error(*error)};
                batch.publish(transfer::move(builder).finish());
            }
            return prepare_record_value({record->turn.id, TurnState::settled, revision + 1,
                                         transfer::move(metadata), transfer::move(batch),
                                         record->turn.conversation},
                                        transfer::move(rollback), include_refs);
        }
        std::set<std::string_view> committed;
        for (auto message : *batch)
            for (auto part = (message->parts).begin(); part != (message->parts).end(); ++part)
                if (auto* result = std::get_if<ir::ToolResult>(&*part))
                    committed.insert(result->call_id);
        std::vector<ir::Message> contexts;
        contexts.reserve(action.contexts.payloads.size());
        for (auto payload = action.contexts.payloads.cbegin();
             payload != action.contexts.payloads.cend(); ++payload) {
            auto parsed = ir::parse_json(*payload);
            if (std::holds_alternative<ir::Error>(parsed))
                return {table_error(std::get<ir::Error>(transfer::move(parsed)))};
            auto decoded = ir::decode_message(std::get<ir::Json>(transfer::move(parsed)));
            if (std::holds_alternative<ir::Error>(decoded))
                return {table_error(std::get<ir::Error>(transfer::move(decoded)))};
            auto message = std::get<ir::Message>(transfer::move(decoded));
            if (message.role != ir::Role::user)
                return {{TableCode::schema, "only user messages can use append_user_once"}};
            if (action.filter_committed) {
                auto call = message.owner.context.text(ir::ContextField::source_call);
                if (!call)
                    return {{TableCode::schema, "invalid completed tool context identity"}};
                if (!committed.contains(*call))
                    continue;
            }
            std::size_t count = 0;
            bool equal = true;
            auto check = [message = &message, count = &count,
                          equal = &equal](ir::Message const* prior) {
                if (prior->message_id != message->message_id)
                    return;
                ++*count;
                *equal &= submission_detail::message_equal(prior, message);
            };
            for (auto prior : *batch)
                check(prior);
            for (auto prior = contexts.cbegin(); prior != contexts.cend(); ++prior)
                check(&*prior);
            if (count > 1)
                return {{TableCode::schema, "user message id is duplicated in L1"}};
            if (count && !equal)
                return {
                    {TableCode::schema, "user message id already belongs to different L1 content"}};
            if (count)
                continue;
            contexts.push_back(transfer::move(message));
        }
        if (contexts.size() > std::numeric_limits<std::uint64_t>::max() - revision - 1)
            return {{TableCode::exhausted, "turn revision exhausted"}};
        auto terminal =
            action.kind == CloseKind::interrupt ? TurnState::interrupted : TurnState::aborted;
        // A provider failure before any mutable response, or an interruption
        // after an already closed reply, changes only the terminal header.
        bool rewrite =
            !contexts.empty() || (!batch->empty() && batch->back()->role == ir::Role::tool);
        if (!rewrite) {
            for (auto message : *batch) {
                if (message->state != ir::State::complete) {
                    rewrite = true;
                    break;
                }
                if (message->role != ir::Role::assistant)
                    continue;
                bool calls = false;
                for (auto part_it = (message->parts).begin(); part_it != (message->parts).end();
                     ++part_it) {
                    auto* part = &*part_it;
                    if (auto* call = std::get_if<ir::ToolCall>(part)) {
                        calls = true;
                        if (!committed.contains(call->call_id)) {
                            rewrite = true;
                            break;
                        }
                    }
                }
                bool native_window =
                    message->replay && message->replay->payload.contains("_pal_compaction");
                if (rewrite || (message->parts.empty() && !native_window) ||
                    (!calls && message->semantic_kind != "assistant_reply")) {
                    rewrite = true;
                    break;
                }
            }
        }
        if (!rewrite) {
            if (!action.reason.empty())
                wire_json::put(&metadata, "settlement_reason", std::exchange(action.reason, {}));
            return prepare_record_value({record->turn.id, terminal, revision + 1,
                                         transfer::move(metadata), transfer::move(batch),
                                         record->turn.conversation},
                                        transfer::move(rollback), include_refs);
        }
        std::vector<ir::Message> closed;
        closed.reserve(batch->size() + contexts.size() + 1);
        for (auto old : *batch) {
            if (old->role == ir::Role::assistant && old->state == ir::State::in_progress) {
                for (auto part = (old->parts).begin(); part != (old->parts).end(); ++part)
                    if (auto* call = std::get_if<ir::ToolCall>(&*part);
                        call && committed.contains(call->call_id))
                        return {{TableCode::schema, "unaccepted response has consumed tool calls"}};
                auto encoded = ir::encode_message(old);
                if (std::holds_alternative<ir::Error>(encoded))
                    return {table_error(std::get<ir::Error>(transfer::move(encoded)))};
                if (!metadata.contains("discarded_assistant_drafts"))
                    wire_json::put(&metadata, "discarded_assistant_drafts", ir::Json::array());
                auto* drafts = &metadata["discarded_assistant_drafts"];
                if (!drafts->is_array())
                    return {{TableCode::schema, "invalid discarded assistant draft ledger"}};
                drafts->push_back(std::get<ir::Json>(transfer::move(encoded)));
                continue;
            }
            auto message = *old;
            if (message.role == ir::Role::assistant) {
                // Compact surviving parts in place and retain their relative order.
                auto kept = message.parts.begin();
                for (auto part = kept; part != message.parts.end(); ++part) {
                    auto* call = std::get_if<ir::ToolCall>(&*part);
                    if (call && !committed.contains(call->call_id))
                        continue;
                    if (kept != part)
                        transfer::install(&*kept, std::exchange(*part, {}));
                    ++kept;
                }
                const bool removed = kept != message.parts.end();
                message.parts.erase(kept, message.parts.end());
                bool native_window =
                    message.replay && message.replay->payload.contains("_pal_compaction");
                if (message.parts.empty() && !native_window)
                    continue;
                std::vector<std::string> surviving;
                for (auto part = (message.parts).begin(); part != (message.parts).end(); ++part)
                    if (auto* call = std::get_if<ir::ToolCall>(&*part))
                        surviving.push_back(call->call_id);
                if (removed && message.replay) {
                    auto repaired = replay_repair::repair(
                        action.repair_root, *std::exchange(message.replay, std::nullopt),
                        surviving);
                    if (std::holds_alternative<replay_repair::Failure>(repaired)) {
                        auto error = std::get<replay_repair::Failure>(transfer::move(repaired));
                        return {{error.code == replay_repair::Code::invalid
                                     ? TableCode::schema
                                     : TableCode::unsupported,
                                 error.diagnostic}};
                    }
                    message.replay.emplace(std::get<ir::Replay>(transfer::move(repaired)));
                }
                if (surviving.empty())
                    message.semantic_kind.assign("assistant_reply");
            }
            message.state = ir::State::complete;
            closed.push_back(transfer::move(message));
        }
        const auto additions = contexts.size();
        for (auto message : transfer::Drain{transfer::move(contexts)}) {
            message.state = ir::State::complete;
            closed.push_back(transfer::move(message));
        }
        if (!closed.empty() && closed.back().role == ir::Role::tool) {
            auto result = make_closure();
            if (std::holds_alternative<TableOutcome>(result))
                return {std::get<TableOutcome>(transfer::move(result))};
            closed.push_back(std::get<ir::Message>(transfer::move(result)));
        }
        if (!action.reason.empty())
            wire_json::put(&metadata, "settlement_reason", std::exchange(action.reason, {}));
        auto sealed = ir::NativeValues::seal_messages(transfer::move(closed));
        if (std::holds_alternative<ir::Error>(sealed))
            return {table_error(std::get<ir::Error>(transfer::move(sealed)))};
        return prepare_record_value(
            {record->turn.id, terminal, revision + additions + 1, transfer::move(metadata),
             MessageSeries(std::get<ir::MessageBatch>(transfer::move(sealed))),
             record->turn.conversation},
            transfer::move(rollback), include_refs);
    }

  public:
    [[nodiscard]] TableRecordPrepared
    prepare_record_action(std::string_view id, RecordAction action, bool include_refs) {
        auto key = lookup(id);
        bool optional = std::holds_alternative<ReplyAction>(action) ||
                        (std::holds_alternative<DiscardAction>(action) &&
                         std::get<DiscardAction>(action).if_present);
        if (!key.outcome) {
            if (optional && key.outcome.code == TableCode::missing)
                return {};
            return {key.outcome};
        }
        auto* record = &*current_->index.find(id)->second;
        if (record->turn.state != TurnState::active) {
            if (optional)
                return {{}, {}, key.token, false};
            return {{TableCode::invalid, "late update rejected on closed turn"}};
        }
        if (record->phase.open() != record->draft.has_value())
            return {{TableCode::invalid, "incoherent streaming round"}};
        return std::visit(
            [this, record, include_refs](auto value) -> TableRecordPrepared {
                using T = std::decay_t<decltype(value)>;
                if constexpr (std::is_same_v<T, DiscardAction>)
                    return prepare_discard(record, transfer::move(value), include_refs);
                else if constexpr (std::is_same_v<T, ReplyAction>)
                    return prepare_reply(record, transfer::move(value), include_refs);
                else
                    return prepare_close(record, transfer::move(value), include_refs);
            },
            transfer::move(action));
    }
    [[nodiscard]] TableRecordPrepared
    prepare_record_rollback(std::string_view id, RecordRollbackPin pin, bool include_refs) {
        auto key = lookup(id);
        if (!key.outcome)
            return {key.outcome};
        auto const* record = &*current_->index.find(id)->second;
        if (!pin.value || pin.owner != owner_ || pin.value->table != table_id_ ||
            pin.value->successor != key.token.value || pin.value->previous.id != id ||
            pin.value->previous.state != TurnState::active ||
            record->turn.state == TurnState::active || record->draft)
            return {{TableCode::stale, "L1 changed during closure rollback"}};
        return prepare_record_value(pin.value->previous, {}, include_refs);
    }

  private:
    // The legacy string view is synchronous only; typed inputs own every field.
    using AuthoredResultInput = std::variant<std::string_view, ir::AuthoredToolResult>;
    [[nodiscard]] TableToolPrepared prepare_tool_value(std::string_view id, std::string message_id,
                                                       AuthoredResultInput payload,
                                                       std::string timestamp, bool capture_rollback,
                                                       bool include_refs,
                                                       std::optional<ToolSuccessHint> hint) {
        auto key = lookup(id);
        if (!key.outcome)
            return {key.outcome};
        auto* record = &*current_->index.find(id)->second;
        if (auto admitted = fragment_admission(record); !admitted)
            return {admitted};
        auto revision = record->draft ? record->draft->revision : record->turn.revision;
        if (revision == std::numeric_limits<std::uint64_t>::max())
            return {{TableCode::exhausted, "turn revision exhausted"}};
        if (message_id.find_first_not_of(" \t\n\r\v\f") == message_id.npos ||
            message_id.find('\0') != message_id.npos)
            return {{TableCode::schema, "invalid tool result message identity"}};
        auto decoded = [](auto payload) -> ir::Result<ir::ToolResult> {
            if (std::holds_alternative<ir::AuthoredToolResult>(payload))
                return ir::decode_authored_tool_result(
                    std::get<ir::AuthoredToolResult>(transfer::move(payload)));
            auto parsed = ir::parse_json(std::get<std::string_view>(payload));
            if (std::holds_alternative<ir::Error>(parsed))
                return std::get<ir::Error>(transfer::move(parsed));
            return ir::decode_tool_result(std::get<ir::Json>(transfer::move(parsed)));
        }(transfer::move(payload));
        if (std::holds_alternative<ir::Error>(decoded))
            return {table_error(std::get<ir::Error>(transfer::move(decoded)))};
        auto result = std::get<ir::ToolResult>(transfer::move(decoded));
        bool call = false, consumed = false, duplicate_message = false;
        std::optional<std::string_view> alias;
        visit_visible(record,
                      [call = &call, consumed = &consumed, duplicate_message = &duplicate_message,
                       alias = &alias, message_id = &message_id, result = &result,
                       hint = &hint](ir::Message const* message, std::size_t) {
                          *duplicate_message |= message->message_id == *message_id;
                          for (auto part_it = (message->parts).begin();
                               part_it != (message->parts).end(); ++part_it) {
                              auto* part = &*part_it;
                              if (auto* request = std::get_if<ir::ToolCall>(part);
                                  request && request->call_id == result->call_id) {
                                  *call = true;
                                  if (*hint)
                                      alias->emplace(invoked_alias(&*request));
                              } else if (auto* prior = std::get_if<ir::ToolResult>(part))
                                  *consumed |= prior->call_id == result->call_id;
                          }
                      });
        if (!call || consumed || duplicate_message)
            return {{TableCode::schema, "late, duplicate, or unknown tool result"}};
        if (hint) {
            if (!alias || alias->empty() || *alias != hint->alias || hint->body.empty() ||
                !ir::valid_utf8(hint->body))
                return {{TableCode::schema, "invalid success hint or paired invocation alias"}};
            if (result.ok && !current_->successes.contains(*alias)) {
                // Never search untrusted stdout for a marker. Only extend the object
                // appended by Execution. A repeated success leaves it byte-identical.
                if (hint->metadata_suffix &&
                    (result.content.empty() || result.content.back() != '}'))
                    return {{TableCode::schema, "invalid tool metadata suffix"}};
                const std::string_view separator =
                    hint->metadata_suffix ? ",\"next_tool_hints\":"
                                          : "\n\nTool result metadata: {\"next_tool_hints\":";
                const auto base =
                    result.content.size() - static_cast<std::size_t>(hint->metadata_suffix);
                const auto remaining = result.content.max_size() - base;
                if (separator.size() >= remaining ||
                    hint->body.size() >= remaining - separator.size())
                    return {{TableCode::limit, "tool result hint extent overflow"}};
                result.content.reserve(base + separator.size() + hint->body.size() + 1);
                result.content.resize(base);
                result.content.append(separator);
                result.content.append(hint->body);
                result.content.push_back('}');
            }
        }
        // Preserve the exact visible predecessor and share its message leaves.
        auto previous = visible_series(record);
        if (std::holds_alternative<TableOutcome>(previous))
            return {std::get<TableOutcome>(transfer::move(previous))};
        auto const* source = &std::get<MessageSeries>(previous);
        auto rollback =
            capture_rollback
                ? ToolRollbackPin{flux_foundry::make_lite_ptr<ToolRollbackProof const>(
                                      ToolRollbackProof{table_id_,
                                                        next_token_,
                                                        result.call_id,
                                                        {std::string(id), TurnState::active,
                                                         revision, record->turn.metadata, *source,
                                                         record->turn.conversation}}),
                                  owner_}
                : ToolRollbackPin{};
        ir::Message message;
        message.role = ir::Role::tool;
        message.message_id.assign(transfer::move(message_id));
        message.semantic_kind.assign("tool_result");
        message.parts.emplace_back(transfer::move(result));
        if (record->turn.conversation.tracked())
            message.owner.conversation.timestamp.emplace<std::string>(transfer::move(timestamp));
        std::vector<ir::Message> added;
        added.emplace_back(transfer::move(message));
        auto sealed = source->append_to_prefix((*source)->size(), transfer::move(added));
        if (std::holds_alternative<ir::Error>(sealed))
            return {table_error(std::get<ir::Error>(transfer::move(sealed)))};
        auto prepared = prepare_owned_value(
            {std::string(id), TurnState::active, revision + 1, record->turn.metadata,
             std::get<MessageSeries>(transfer::move(sealed)), record->turn.conversation},
            transfer::move(rollback), include_refs);
        prepared.position = (*source)->size();
        return prepared;
    }

  public:
    [[nodiscard]] TableToolPrepared prepare_tool_result(std::string_view id, std::string message_id,
                                                        std::string_view payload,
                                                        std::string timestamp,
                                                        bool capture_rollback, bool include_refs,
                                                        std::optional<ToolSuccessHint> hint) {
        return prepare_tool_value(id, transfer::move(message_id), payload,
                                  transfer::move(timestamp), capture_rollback, include_refs,
                                  transfer::move(hint));
    }
    [[nodiscard]] TableToolPrepared prepare_tool_result(std::string_view id, std::string message_id,
                                                        std::string_view payload,
                                                        std::string timestamp,
                                                        bool capture_rollback, bool include_refs) {
        return prepare_tool_result(id, transfer::move(message_id), payload,
                                   transfer::move(timestamp), capture_rollback, include_refs, {});
    }

    [[nodiscard]] TableToolPrepared
    prepare_typed_tool_result(std::string_view id, std::string message_id,
                              ir::AuthoredToolResult input, std::string timestamp,
                              bool capture_rollback, bool include_refs,
                              std::optional<ToolSuccessHint> hint) {
        return prepare_tool_value(id, transfer::move(message_id), transfer::move(input),
                                  transfer::move(timestamp), capture_rollback, include_refs,
                                  transfer::move(hint));
    }
    [[nodiscard]] TableToolPrepared prepare_tool_rollback(std::string_view id,
                                                          std::string_view call_id,
                                                          ToolRollbackPin pin, bool include_refs) {
        auto key = lookup(id);
        if (!key.outcome)
            return {key.outcome};
        auto const* record = &*current_->index.find(id)->second;
        if (!pin.value || pin.owner != owner_ || pin.value->table != table_id_ ||
            pin.value->successor != key.token.value || pin.value->previous.id != id ||
            pin.value->call_id != call_id || record->turn.state != TurnState::active ||
            record->draft)
            return {{TableCode::stale, "cannot roll back tool result after unrelated L1 progress"}};
        if (record->turn.messages->empty())
            return {{TableCode::schema, "tool rollback record empty"}};
        auto const* last = record->turn.messages->back();
        if (last->parts.size() != 1 ||
            !std::holds_alternative<ir::ToolResult>(last->parts.front()) ||
            std::get<ir::ToolResult>(last->parts.front()).call_id != call_id)
            return {{TableCode::schema, "tool rollback result identity changed"}};
        return prepare_owned_value(pin.value->previous, {}, include_refs);
    }
    template <class Decode = decltype(&decode_turn)>
    [[nodiscard]] TableCompactPrepared
    prepare_compact_install(FrozenSpanPin pin, SubmissionPosition cut, std::string stamp,
                            std::string seed_payload, bool include_refs, Decode decode) {
        auto fence = validate_frozen_span(transfer::move(pin), cut, stamp);
        if (!fence.outcome)
            return {fence.outcome};
        if (!fence.seen)
            return {{TableCode::stale, "frozen compact span changed"}};
        auto decoded = decode(seed_payload);
        if (std::holds_alternative<TableOutcome>(decoded))
            return {std::get<TableOutcome>(transfer::move(decoded))};
        return prepare_compact_install_decoded(cut, std::get<DecodedTurn>(transfer::move(decoded)),
                                               include_refs);
    }
    [[nodiscard]] TableCompactPrepared
    prepare_compact_install(FrozenSpanPin pin, SubmissionPosition cut, std::string stamp,
                            std::string seed_payload, bool include_refs) {
        return prepare_compact_install(transfer::move(pin), transfer::move(cut),
                                       transfer::move(stamp), transfer::move(seed_payload),
                                       include_refs, decode_turn);
    }

    [[nodiscard]] TableCompactPrepared
    prepare_owned_compact_install(FrozenSpanPin pin, OwnerStamp stamp, Turn seed, bool include_refs,
                                  std::optional<FixedPreambleCommit> next_preamble) {
        auto fence = validate_owned_compact_span(transfer::move(pin), stamp);
        if (!fence.outcome)
            return {fence.outcome};
        if (!fence.seen)
            return {{TableCode::stale, "native frozen compact source changed"}};
        if (seed.id != "compact-summary" || !seed.metadata.is_object() || !seed.messages ||
            seed.messages->size() != 1 || seed.messages->front()->role != ir::Role::assistant ||
            seed.messages->front()->state != ir::State::complete ||
            seed.messages->front()->semantic_kind != "runtime_context_summary")
            return {{TableCode::schema, "invalid native compact seed"}};
        if (next_preamble) {
            if (auto valid = next_preamble->validate(stamp.incarnation, stamp.generation); !valid)
                return {valid};
            if (seed.metadata.contains("prompt_context_state"))
                return {{TableCode::schema, "duplicate compact preamble authority"}};
            ir::Json stable = ir::Json::array();
            for (auto message_it = (*next_preamble->messages.get()).begin();
                 message_it != (*next_preamble->messages.get()).end(); ++message_it) {
                auto* message = &*message_it;
                auto encoded = ir::encode_message(message);
                if (std::holds_alternative<ir::Error>(encoded))
                    return {table_error(std::get<ir::Error>(transfer::move(encoded)))};
                stable.push_back(std::get<ir::Json>(transfer::move(encoded)));
            }
            // Use the existing checkpoint/restore record schema. The summary's
            // metadata owns the same pin as later ordinary records, not an
            // additional provider-facing History message.
            wire_json::put(&seed.metadata, "prompt_context_state",
                           {{"version", 1},
                            {"stable", transfer::move(stable)},
                            {"preamble_epoch", std::exchange(next_preamble->epoch, {})},
                            {"preamble_sources", std::exchange(next_preamble->sources, {})},
                            {"sources", ir::Json::object()},
                            {"events", ir::Json::object()}});
        }
        auto decoded = validate_turn(transfer::move(seed));
        if (std::holds_alternative<TableOutcome>(decoded))
            return {std::get<TableOutcome>(transfer::move(decoded))};
        return prepare_compact_install_decoded({stamp.whole, stamp.intra},
                                               std::get<DecodedTurn>(transfer::move(decoded)),
                                               include_refs);
    }
    [[nodiscard]] TableCompactPrepared prepare_owned_compact_install(FrozenSpanPin pin,
                                                                     OwnerStamp stamp, Turn seed,
                                                                     bool include_refs) {
        return prepare_owned_compact_install(transfer::move(pin), transfer::move(stamp),
                                             transfer::move(seed), include_refs, {});
    }

  private:
    struct CompactPlan {
        Data data;
        std::vector<std::string> order;
        std::set<std::string, std::less<>> retained;
        std::vector<ToolReferencePin> refs;
        std::size_t new_count = 0;
        TableOutcome add_new(TurnTable const* table, bool include_refs, DecodedTurn value) {
            auto const* id = &value.value.id;
            if (data.index.contains(*id))
                return {TableCode::duplicate, "duplicate compact successor identity"};
            if (new_count > std::numeric_limits<std::uint64_t>::max() - table->next_token_)
                return {TableCode::exhausted, "compact record token exhausted"};
            if (include_refs) {
                auto facts = tool_reference_facts(value.value.id, *value.value.messages);
                if (std::holds_alternative<TableOutcome>(facts))
                    return std::get<TableOutcome>(transfer::move(facts));
                refs.push_back(std::get<ToolReferencePin>(transfer::move(facts)));
            }
            auto token = table->next_token_ + new_count++;
            data.records.push_back(Record{.token = token,
                                          .turn = std::exchange(value.value, {}),
                                          .phase = {},
                                          .draft = {},
                                          .protocol = transfer::move(value).protocol});
            auto node = std::prev(data.records.end());
            if (auto preamble = data.prepare_last_preamble(&*table->current_); !preamble)
                return preamble;

            index_record(&*node);
            for (auto alias = node->successful_tools.cbegin();
                 alias != node->successful_tools.cend(); ++alias)
                ++data.successes[*alias];
            if (data.summary.source_id.empty()) {
                auto summary = summary_in(&*node);
                if (!summary.source_id.empty())
                    data.summary.refresh(transfer::move(summary));
            }
            data.index.emplace(node->turn.id, node);
            order.push_back(node->turn.id);
            return {};
        }
        TableOutcome add_retained(TurnTable const* table, Record const* old) {
            auto const* id = &old->turn.id;
            if (data.index.contains(*id))
                return {TableCode::duplicate, "duplicate compact successor identity"};
            // Reserve index and ordering nodes now; no current-table iterator is
            // retained in the plan. Publication resolves the exact retained ID.
            if (data.summary.source_id.empty()) {
                auto summary = summary_in(old);
                if (!summary.source_id.empty())
                    data.summary.refresh(transfer::move(summary));
            }
            data.index.emplace(*id, std::list<Record>::iterator{});
            order.push_back(*id);
            retained.insert(*id);
            for (auto alias = old->successful_tools.cbegin(); alias != old->successful_tools.cend();
                 ++alias)
                ++data.successes[*alias];
            data.legacy_candidates += old->legacy_candidate;
            if (!old->preamble_epoch.empty()) {
                auto source = table->current_->preambles.find(old->preamble_epoch);
                if (source == table->current_->preambles.end())
                    return {TableCode::schema, "retained preamble unavailable"};
                auto entry = data.preambles.find(old->preamble_epoch);
                if (entry == data.preambles.end()) {
                    auto value = source->second;
                    value.count = 1;
                    data.preambles.emplace(old->preamble_epoch, transfer::move(value));
                } else
                    ++entry->second.count;
            }
            return {};
        }
    };
    [[nodiscard]] TableCompactPrepared
    prepare_compact_install_decoded(SubmissionPosition cut, DecodedTurn seed, bool include_refs) {
        if (seed.value.state != TurnState::settled || seed.value.messages->empty())
            return {{TableCode::schema, "compact seed must be a settled record"}};
        auto seed_id = seed.value.id;
        constexpr auto max = std::numeric_limits<std::uint64_t>::max();
        if (!next_ticket_ || !next_token_ || epoch_ == max)
            return {{TableCode::exhausted, "compact record identity exhausted"}};
        CompactPlan plan;
        std::vector<std::string> retired;
        plan.order.reserve(current_->records.size() - static_cast<std::size_t>(cut.whole) + 1);
        retired.reserve(static_cast<std::size_t>(cut.whole));
        TableNumber active_successor{};
        if (auto result = plan.add_new(this, include_refs, transfer::move(seed)); !result)
            return {result};
        auto it = current_->records.begin();
        for (std::size_t i = 0; i < cut.whole; ++i, ++it)
            if (it->turn.id != seed_id)
                retired.push_back(it->turn.id);
        for (std::size_t i = static_cast<std::size_t>(cut.whole); it != current_->records.end();
             ++i, ++it) {
            bool boundary = i == cut.whole && cut.intra;
            if (!boundary && !it->draft) {
                if (auto result = plan.add_retained(this, &*it); !result)
                    return {result};
                continue;
            }
            auto revision = it->draft ? it->draft->revision : it->turn.revision;
            if (revision == max)
                return {{TableCode::exhausted, "compact suffix revision exhausted"}};
            auto begin = boundary ? static_cast<std::size_t>(cut.intra) : 0;
            auto extent = visible_extent(&*it);
            if (begin > extent)
                return {{TableCode::stale, "compact suffix changed"}};
            auto visible = visible_series(&*it);
            if (std::holds_alternative<TableOutcome>(visible))
                return {std::get<TableOutcome>(transfer::move(visible))};
            auto sealed = std::get<MessageSeries>(visible).slice(begin, extent);
            if (std::holds_alternative<ir::Error>(sealed))
                return {table_error(std::get<ir::Error>(transfer::move(sealed)))};
            auto metadata = it->turn.metadata;
            if (boundary && it->turn.state == TurnState::active) {
                metadata.erase("compact_retained_result_refs");
                metadata.erase("prompt_context_state");
            }
            auto value = validate_turn(
                {it->turn.id, it->turn.state, revision + 1, transfer::move(metadata),
                 std::get<MessageSeries>(transfer::move(sealed)), it->turn.conversation});
            if (std::holds_alternative<TableOutcome>(value))
                return {std::get<TableOutcome>(transfer::move(value))};
            if (auto result =
                    plan.add_new(this, include_refs, std::get<DecodedTurn>(transfer::move(value)));
                !result)
                return {result};
            if (it->turn.state == TurnState::active)
                active_successor.value = plan.data.records.back().token;
        }
        auto seed_token = next_token_;
        auto ticket = next_ticket_++;
        next_token_ += plan.new_count;
        pending_.try_emplace(ticket, Candidate{TableChange::compact_replace,
                                               epoch_,
                                               std::exchange(plan.data, {}),
                                               {},
                                               std::exchange(plan.order, {}),
                                               std::exchange(plan.retained, {})});
        return {{},
                {ticket},
                {seed_token},
                std::exchange(plan.refs, {}),
                transfer::move(retired),
                active_successor};
    }

  public:
    [[nodiscard]] TableOutcome publish(TableNumber ticket) noexcept {
        if (!on_owner())
            return {TableCode::wrong_owner, "foreign turn owner"};
        auto pos = pending_.find(ticket.value);
        if (pos == pending_.end())
            return {TableCode::wrong_ticket, "unknown turn candidate"};
        auto* p = &pos->second;
        if (p->epoch != epoch_)
            return {TableCode::stale, "turn table changed during preparation"};
        // Validate every retirement before any state change. The generated
        // Open -> Idle Retire edge is statically checked and has no runtime guard.
        auto coherent = [](Record const* r) { return r->phase.open() == r->draft.has_value(); };
        if (p->kind == TableChange::replace) {
            if (!coherent(&*current_->index.find(p->data.records.front().turn.id)->second))
                return {TableCode::invalid, "incoherent round retirement"};
        } else if (p->kind == TableChange::replace_all || p->kind == TableChange::compact_replace) {
            for (auto old = current_->records.cbegin(); old != current_->records.cend(); ++old)
                if (!coherent(&*old))
                    return {TableCode::invalid, "incoherent round retirement"};
        }
        if (p->kind == TableChange::compact_replace) {
            if (p->compact_order.size() != p->data.index.size())
                return {TableCode::invalid, "incoherent compact order"};
            for (auto id = p->compact_order.cbegin(); id != p->compact_order.cend(); ++id) {
                if (!p->data.index.contains(*id))
                    return {TableCode::invalid, "compact successor missing"};
                if (p->compact_retained.contains(*id)) {
                    auto old = current_->index.find(*id);
                    if (old == current_->index.end() || old->second->draft)
                        return {TableCode::stale, "compact retained record changed"};
                }
            }
        }
        bool closed_change =
            p->kind == TableChange::replace_all || p->kind == TableChange::compact_replace;
        if (!closed_change) {
            auto const* incoming = &p->data.records.front().turn;
            closed_change = incoming->state != TurnState::active;
            if (p->kind == TableChange::replace)
                closed_change |=
                    current_->index.find(incoming->id)->second->turn.state != TurnState::active;
        }
        if (!p->txn.dispatch<TurnTxn::Event::Publish>())
            return {TableCode::invalid, "illegal turn publication"};
        if (p->kind == TableChange::append) {
            current_->records.splice(current_->records.end(), p->data.records);
            current_->index.merge(p->data.index);
            add_successes(&p->data);
            add_preambles(&p->data);
        } else if (p->kind == TableChange::replace) {
            auto replacement = p->data.records.begin();
            auto index = current_->index.find(replacement->turn.id);
            auto old = index->second;
            if (!retire(&*old))
                return {TableCode::invalid, "illegal round retirement"};
            // Splice the prepared node instead of move-assigning a generated
            // machine (its assignment is not declared noexcept by Jacquard).
            remove_successes(&*old);
            remove_preamble(&*old);
            add_successes(&p->data);
            add_preambles(&p->data);
            current_->records.splice(old, p->data.records, replacement);
            current_->index.erase(index);
            current_->index.merge(p->data.index);
            current_->records.erase(old);
        } else if (p->kind == TableChange::compact_replace) {
            for (auto old = current_->records.begin(); old != current_->records.end(); ++old)
                if (!p->compact_retained.contains(old->turn.id) && !retire(&*old))
                    return {TableCode::invalid, "illegal round retirement"};
            std::list<Record> merged;
            for (auto id = p->compact_order.cbegin(); id != p->compact_order.cend(); ++id) {
                auto target = p->data.index.find(*id);
                if (p->compact_retained.contains(*id)) {
                    auto old = current_->index.find(*id);
                    auto node = old->second;
                    p->data.index.erase(target);
                    p->data.index.insert(current_->index.extract(old));
                    merged.splice(merged.end(), current_->records, node);
                } else
                    merged.splice(merged.end(), p->data.records, target->second);
            }
            p->data.records.splice(p->data.records.end(), merged);
        } else {
            for (auto old = current_->records.begin(); old != current_->records.end(); ++old)
                if (!retire(&*old))
                    return {TableCode::invalid, "illegal round retirement"};
        }
        if (p->kind == TableChange::replace_all || p->kind == TableChange::compact_replace) {
            current_.emplace(std::exchange(p->data, {}));
            prune_conversation_stamps();
        } else
            current_->summary.refresh(std::exchange(p->data.summary, {}));
        ++epoch_;
        if (closed_change) {
            settled_epoch_ = epoch_;
            for (auto selection = selections_.begin(); selection != selections_.end(); ++selection)
                selection->emplace(SelectionCache{});
            settled_checklist_.reset();
        }
        pending_.erase(pos);
        return {};
    }
    [[nodiscard]] TableOutcome abort(TableNumber ticket) noexcept {
        if (!on_owner())
            return {TableCode::wrong_owner, "foreign turn owner"};
        auto pos = pending_.find(ticket.value);
        if (pos == pending_.end())
            return {TableCode::wrong_ticket, "unknown turn candidate"};
        if (!pos->second.txn.dispatch<TurnTxn::Event::Discard>())
            return {TableCode::invalid, "illegal turn discard"};
        pending_.erase(pos);
        return {};
    }
};
inline std::variant<ir::Message, TableOutcome>
ProjectionFacts::project(ir::Message const* message, ir::Region region, bool active_generation,
                         HistoricalArtifactProjection artifacts) {
    return TurnTable::wire_projection(message, region, this, active_generation, artifacts);
}
} // namespace pal::native_v1::history
