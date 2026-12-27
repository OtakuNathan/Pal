#pragma once
#include "transfer.hpp"
#include "pal_native/prompt_ir.hpp"
#include "pal_native/model_diagnostics.hpp"
#include "pal_native/io_port.hpp"
#include "pal_native/model_strategy.hpp"
#include "pal_native/model_continuation.hpp"
#include "pal_native/anthropic_cache_evidence.hpp"
#include "pal_native/http.hpp"
#include "pal_native/websocket.hpp"
#include "pal_native/secret_values.hpp"
#include "pal_native/model_access_values.hpp"

namespace pal::native_v1::model {
// Stable semantic service vocabulary. Shapes and model rules never extend
// this closed operation set. New shape identities are configuration values.
struct StreamId {
    std::uint64_t value;
    friend bool operator==(StreamId, StreamId) = default;
};
struct MarkerCarrierTicket {
    std::uint64_t sequence = 0;
    friend bool operator==(MarkerCarrierTicket, MarkerCarrierTicket) = default;
};
using KeepaliveTicket = std::variant<anthropic_cache::Ticket, MarkerCarrierTicket>;
struct GenerationCacheScope {
    std::string turn, frontier_turn;
    bool keepalive_requested = false;
    std::optional<KeepaliveTicket> compact_claim{};
};
enum class GenerationPurpose : std::uint8_t {
    conversation,
    semantic_compaction,
    side_question,
    tool_transform,
    isolated_text
};
// Typed owner context, independent of provider wire and projection scope.
// Legacy scope is consulted only if the canonical logical scope is empty.
struct GenerationContext {
    GenerationPurpose purpose = GenerationPurpose::conversation;
    std::string legacy_scope;
    // Owner-authorized, inclusive boundary of the last durably sealed round.
    // It is not a turn boundary and does not change provider-visible regions.
    std::string sealed_round_through{};
};
struct Generate {
    ir::RequestRef request;
    std::string response_message_id;
    bool streaming = false;
    std::uint32_t timeout_ms = 30000;
    // Compatibility proof while the Python request compiler still exists.
    // Native-owned projections omit this value.
    std::optional<ir::Json> expected_wire{};
    std::optional<GenerationCacheScope> cache_scope{};
    GenerationContext context{};
    std::optional<AccessAuthorization> authorization{}; // model image only
};
struct Next {
    StreamId id;
};
struct Cancel {
    StreamId id;
};
enum class GenerationDisposition : std::uint8_t { discard, accept };
struct Close {
    StreamId id;
    GenerationDisposition disposition = GenerationDisposition::discard;
    bool keepalive_authorized = true; // host's exact current resident capture
};
// Cold transport retirement preserves accepted semantic/projection state.
struct DeactivateTransport {};
// Turn close is an owner-lifecycle action, not a provider operation.
struct RetireCacheTurn {
    std::string turn;
};
struct CacheTurnRetired {
    std::uint64_t scopes = 0;
};
// Exact accepted shape carrier; auxiliary work never replans the turn.
struct PrepareKeepalive {
    KeepaliveTicket ticket;
    std::uint32_t timeout_ms = 30000;
};
struct DropKeepalive {
    KeepaliveTicket ticket;
};
struct Compact {
    ir::RequestRef request;
    std::uint64_t target_input_tokens;
    std::uint32_t timeout_ms = 30000;
    bool full_projection = false;
};
enum class CountMode { generation, compact_source };
struct Count {
    ir::RequestRef request;
    std::uint32_t timeout_ms = 30000;
    CountMode mode = CountMode::generation;
    bool full_projection = false;
};
enum class AuxKind { count, compact, describe_compact };
struct PrepareAux {
    ir::RequestRef request;
    AuxKind kind;
    CountMode mode = CountMode::generation;
    std::uint64_t target_input_tokens = 0;
    std::uint32_t timeout_ms = 30000;
    bool full_projection = false;
};
enum class FailureKind {
    invalid_request,
    unsupported,
    unavailable,
    closed,
    transport,
    provider,
    protocol
};
enum class Extent { not_submitted, unknown, submitted };
// Provider-reported facts only. Missing evidence is not a negative report.
struct InputTransformation {
    std::optional<std::string> id, action, reason, type;
};
struct ProviderResponseEvidence {
    std::optional<std::string> reasoning_context;
    std::optional<std::vector<InputTransformation>> input_transformations;
    std::optional<std::vector<std::string>> output_reasoning_ids;
    std::optional<ir::Json> cache_diagnostics;
    std::optional<std::string> generation_id, returned_model, actual_provider, service_tier;
    std::optional<ir::Usage> usage;
    bool empty() const noexcept {
        return !reasoning_context && !input_transformations && !output_reasoning_ids &&
               !cache_diagnostics && !generation_id && !returned_model && !actual_provider &&
               !service_tier && !usage;
    }
};
struct Failure {
    FailureKind kind;
    Extent extent;
    std::string diagnostic;
    std::optional<unsigned> http_status;
    ir::Json provider_detail = nullptr;
    std::optional<ir::ErrorKind> ir_error = {};
    ProviderResponseEvidence evidence{};
    DiagnosticFramesPin diagnostic_frames{};
    std::optional<AccessFailureEvidence> access{};
};
// A decoder publishes final provider evidence only after its last observation.
// Retain transport diagnostics, submission extent and access details as-is.
[[nodiscard]] inline Failure reported_failure(Failure issue, ProviderResponseEvidence evidence) {
    return {issue.kind,
            issue.extent,
            std::exchange(issue.diagnostic, {}),
            issue.http_status,
            std::exchange(issue.provider_detail, nullptr),
            issue.ir_error,
            transfer::move(evidence),
            std::exchange(issue.diagnostic_frames, {}),
            transfer::move(issue).access};
}
enum class CacheMarkerRoot : std::uint8_t { input, messages };
enum class CacheMarkerLabel : std::uint8_t { stable, anchor_fixed, tail_current, tail_previous };
struct CacheMarkerPoint {
    CacheMarkerLabel label;
    CacheMarkerLane lane;
    std::uint64_t item, block, message_position;
    bool closed_anchor;
    std::string message_id, fingerprint;
    std::uint64_t prefix_tokens;
    std::string parent_item_type;
    bool continuity_only = false;
    CacheMarkerRoot root = CacheMarkerRoot::input;
};
struct CacheMarkerEvidence {
    CacheMarkerMode mode;
    bool gateway;
    std::uint64_t lookup_limit;
    std::string cache_key;
    std::uint64_t estimated_prefix_tokens, estimated_context_tokens;
    bool instructions_are_suffix;
    std::vector<CacheMarkerPoint> points;
    CacheMarkerRoot root = CacheMarkerRoot::input;
};
struct GenerationEvidence {
    std::optional<CacheMarkerEvidence> markers;
    ir::WireDescriptionRef wire_description;
    std::optional<anthropic_cache::Evidence> anthropic{};
};
struct StreamOpened {
    StreamId id;
    std::uint64_t wire_bytes = 0;
    GenerationEvidence evidence{};
    // Set only for the actual standalone Compact wire, never a count or
    // resident generation receipt. Zero is a reported count, not absence.
    std::optional<std::uint64_t> compact_marker_count{};
};
using GenerateResult = std::variant<StreamOpened, Failure>;
struct WireSendReceipt {
    std::uint64_t bytes;
    bool previous_parent;
};
struct Activity {
    // Generic lower HTTP admission evidence, not provider semantic output.
    std::optional<unsigned> http_status{};
    std::vector<http::Header> headers{};
    ProviderResponseEvidence evidence{};
    std::optional<WireSendReceipt> wire_send{};
    bool first_socket_frame = false; // actual lower payload receipt, not an HTTP head
};
struct TextDelta {
    std::string text;
};
struct ReasoningDelta {
    std::string text;
    bool redacted = false;
};
// A validated call observation is still request-local evidence. Only the
// joined response and the L1 acceptance contract can grant execution authority.
struct ToolDelta {
    ir::ToolCall call;
};
enum class ItemKind { message, reasoning, tool_call, unknown };
struct ItemCommitted {
    std::string item_id;
    ItemKind kind;
    // Connect a provider item identity to its typed call without duplicating
    // argument JSON. This is a provider commitment, not L1 acceptance.
    std::optional<std::string> tool_call_id = {};
};
// The selected shape/model, not the HTTP/host layer, certifies that the replay
// already has the accepted semantic inventory and requires no adapter
// rewrite. Unproven responses retain the explicit compatibility path.
enum class ReplayProof : std::uint8_t { unproven, exact };
struct Completed {
    ir::ResponseRef response;
    ReplayProof replay = ReplayProof::unproven;
    ProviderResponseEvidence evidence{};
    DiagnosticFramesPin diagnostic_frames{};
};
// Output recovery consumes only immutable accepted native fragments. The
// shape image owns replay repair/join; the resident never names a wire key.
struct RecoveryFragment {
    ir::ResponseRef response;
    std::vector<std::string> attempt_ids;
};
enum class RecoveryOperation : std::uint8_t { sanitize, merge };
struct RecoveryTransform {
    RecoveryOperation operation;
    std::vector<RecoveryFragment> retained, discarded;
};
using RecoveryResult = std::variant<Completed, Failure>;
struct KeepaliveCompleted {
    ProviderResponseEvidence evidence;
};
struct Cancelled {};
// A compact proposal is a value, not L1 installation authority.
struct CompactionProposal {
    // Opaque provider-owned output; the history owner still decides whether
    // and how to install a validated continuation window.
    ir::Json output = ir::Json::array();
    ir::Json usage = ir::Json::object();
    // Only the explicit reporting fields, never a second copy of opaque output.
    ir::Json diagnostics = ir::Json::object();
    // Shape-owned normalization; raw usage is retained for legacy export.
    std::optional<ir::Usage> normalized_usage{};
};
using CompactResult = std::variant<CompactionProposal, Failure>;
struct Counted {
    std::uint64_t input_tokens;
};
using CountResult = std::variant<Counted, Failure>;
// Pure projection evidence. No stream, submission, history installation or
// mutable borrow is granted by this receipt.
struct CompactionEvidence {
    ir::Json covered_prefix = ir::Json::array();
    std::optional<std::string> effective_effort;
};
using DescribeCompactResult = std::variant<CompactionEvidence, Failure>;
using AuxPrepareResult = std::variant<StreamOpened, Counted, Failure, CompactionEvidence>;
using Observation =
    std::variant<Activity, TextDelta, ReasoningDelta, ToolDelta, ItemCommitted, Completed,
                 Cancelled, Failure, Counted, CompactionProposal, KeepaliveCompleted>;
// A model image owns per-stream semantic adaptation. It receives only
// typed observations, never transport authority or history installation.
struct HookBatch {
    Observation first = Activity{};
    std::vector<Observation> tail;
};
class ResponseHook {
  public:
    virtual HookBatch observe(Observation) noexcept = 0;
    virtual ~ResponseHook() = default;
};
using HookStart = std::variant<std::unique_ptr<ResponseHook>, Failure>;
// A model-owned proof fold over a request's replay inventory. Only
// marked provider-private fragments carry copied semantic/raw parts.
// Normal history does not transfer payloads into the model policy.
struct ReplayReviewInput {
    ir::Role role;
    ir::Region region;
    bool continuation, hidden_fragment, exact_endpoint;
    std::string message_id;
    std::vector<ir::Part> raw, accepted;
};
class ReplayReview {
  public:
    virtual std::unique_ptr<ReplayReview> clone() const noexcept = 0;
    virtual ir::Status consume(ReplayReviewInput) noexcept = 0;
    virtual ir::Status finish() const noexcept = 0;
    virtual ~ReplayReview() = default;
};
// Projection copies fork the proof state, never share a mutable validator.
class ReplayReviewSlot {
    std::unique_ptr<ReplayReview> value_;

  public:
    ReplayReviewSlot() = default;
    ReplayReviewSlot(ReplayReviewSlot const& other)
        : value_(other.value_ ? other.value_->clone() : nullptr) {}
    ReplayReviewSlot(ReplayReviewSlot&&) noexcept = default;
    ReplayReviewSlot& operator=(ReplayReviewSlot const&) = delete;
    ReplayReviewSlot& operator=(ReplayReviewSlot&&) = delete;
    ir::Status consume(ReplayReviewInput input) noexcept {
        return value_ ? value_->consume(transfer::move(input)) : ir::Status{};
    }
    ir::Status finish() const noexcept {
        return value_ ? value_->finish() : ir::Status{};
    }
    bool bound() const noexcept {
        return bool(value_);
    }
    void bind(std::unique_ptr<ReplayReview> value) noexcept {
        value_.reset(value.release());
    }
};
// The shape decodes both effective and diagnostic source payloads into
// typed parts. The model may prove a transformed replay, but neither the
// source payload nor a metadata flag alone is acceptance authority.
struct ReplaySourceAttempt {
    ir::Json payload;
    std::vector<ir::Part> parts;
};
struct AcceptedReplayInput {
    bool exact_endpoint;
    std::string message_id;
    ir::Replay replay;
    std::vector<ir::Part> effective, accepted;
    std::vector<ReplaySourceAttempt> source;
    bool merged_source = false;
};
class ModelResponseHooks {
  public:
    virtual ir::Result<ir::Json> normalize_tool_input(std::string, ir::Json) const noexcept = 0;
    virtual bool requires_reasoning_signature() const noexcept = 0;
    virtual HookStart start(ir::RequestRef) const noexcept = 0;
    virtual std::unique_ptr<ReplayReview> replay_review() const noexcept = 0;
    virtual ir::Status verify_accepted_replay(AcceptedReplayInput) const noexcept = 0;
    virtual ~ModelResponseHooks() = default;
};
using ModelHookAccess = lease::access::shared_access<ModelResponseHooks const>;
// Optional model-owned wire adaptation. Shapes transfer only the new
// owned item or root surface, and validate response items using read Lease.
// A model cannot mutate a sealed projection or the resident transport.
struct SocketReusePolicy {
    std::uint64_t max_age_ms;
};
class ModelWirePolicy {
  public:
    virtual ir::Result<ir::Json> input_item(ir::Json) const noexcept = 0;
    virtual ir::Result<ir::Json> request_root(ir::Json) const noexcept = 0;
    virtual ir::Status
        validate_response_item(lease::access::shared_access<ir::Json const>) const noexcept = 0;
    virtual bool requires_completed_event() const noexcept = 0;
    virtual std::optional<SocketReusePolicy> socket_reuse() const noexcept = 0;
    virtual ~ModelWirePolicy() = default;
};
using ModelWireAccess = lease::access::shared_access<ModelWirePolicy const>;
struct CancelSignalled {};
using CancelResult = std::variant<CancelSignalled, Failure>;
struct Joined {
    std::optional<anthropic_cache::SettlementEvidence> anthropic{};
    std::uint64_t keepalive_token = 0;        // host-issued, never supplied by the shape
    std::optional<KeepaliveTicket> carrier{}; // exact opaque shape carrier authority
    bool carrier_requires_current_left = false;
};
using CloseResult = std::variant<Joined, Failure>;
// A cold, explicitly user-initiated selection has no generation admission.
struct ColdAccessSelection {
    std::string endpoint, model, url, shape, auth, transport, credential_ref, profile;
};
enum class AccessSelectionDisposition : std::uint8_t { not_applicable, no_change, rearmed };
using AccessSelectionResult = std::variant<AccessSelectionDisposition, Failure>;
using CacheRetireResult = std::variant<CacheTurnRetired, Failure>;
enum class GenerationTransport : std::uint8_t { http, websocket };
struct EndpointConfig {
    std::string endpoint_id, model_id, base_url;
    ir::ShapeId shape;
    std::vector<http::Header> headers;
    ir::Json model_options = ir::Json::object();
    std::optional<StrategyAccess> strategy{};
    std::optional<ModelHookAccess> response_hooks{};
    std::optional<ContinuationAccess> continuation{};
    std::optional<ModelWireAccess> wire_policy{};
    GenerationTransport generation_transport = GenerationTransport::http;
};
// Resident-owned transport services. Generations retain owning port pins, never
// link their own network executor or acquire a second scheduling authority.
struct HttpIo {
    virtual http::Admission submit(http::Request) noexcept = 0;
    virtual http::NextAdmission next(http::RequestId, http::ReceiverPin) noexcept = 0;
    virtual bool cancel(http::RequestId) noexcept = 0;
    virtual ~HttpIo() = default;
};
struct SocketIo {
    virtual ws::Admission submit(ws::Action, ws::ReceiverPin) noexcept = 0;
    virtual void shutdown() noexcept = 0;
    virtual ~SocketIo() = default;
};
using SocketCreation = std::variant<std::unique_ptr<SocketIo>, ws::InitFailure>;
struct WebSocketIo {
    virtual SocketCreation stage(ws::Connect) noexcept = 0;
    virtual ~WebSocketIo() = default;
};
// The resident seals byte storage, independently of the HTTP transport.
// Images borrow this factory; returned refs have resident-owned deleters.
struct WireStorage {
    virtual http::UploadChunk seal(std::string) = 0;
    // The resident owns the allocation's control block and deleter. A shape
    // may opt in to contiguous storage; fixtures/older port implementations
    // which cannot provide it keep the existing independently sealed chunks.
    virtual std::unique_ptr<http::UploadArena> reserve_upload(std::size_t) {
        return {};
    }
    virtual ~WireStorage() = default;
};
struct IoPorts {
    IoPort<HttpIo> http{};
    IoPort<WebSocketIo> websocket{};
    IoPort<WireStorage> wire_storage{};
    IoPort<security::SecretIo> secrets{};
};
}
