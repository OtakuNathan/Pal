#pragma once
#include "transfer.hpp"
#include "pal_native/model_instance.hpp"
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
    std::optional<unsigned> http_status{};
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
    template <class, class> friend class image::Instance;
    friend struct image::Release<ResponseHook>;
    struct Operations;
    Operations const* const ops_;
    explicit ResponseHook(Operations const* ops) noexcept : ops_(ops) {}
    ~ResponseHook() = default;
    ResponseHook(ResponseHook const&) = delete;
    ResponseHook& operator=(ResponseHook const&) = delete;
    struct Operations {
        HookBatch (*observe)(ResponseHook*, Observation) noexcept;
        void (*destroy)(ResponseHook*) noexcept;
    };
    template <class Box> static consteval Operations bind() {
        return {[](ResponseHook* self, Observation value) noexcept {
                    static_assert(noexcept(Box::get(self)->observe(Observation{})));
                    return Box::get(self)->observe(transfer::move(value));
                },
                Box::destroy};
    }

  public:
    HookBatch observe(Observation value) noexcept {
        return ops_->observe(this, transfer::move(value));
    }
};
using ResponseHookOwner = image::Owner<ResponseHook>;
using HookStart = std::variant<ResponseHookOwner, Failure>;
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
class ReplayReview;
using ReviewOwner = image::Owner<ReplayReview>;
class ReplayReview {
    template <class, class> friend class image::Instance;
    friend struct image::Release<ReplayReview>;
    struct Operations;
    Operations const* const ops_;
    explicit ReplayReview(Operations const* ops) noexcept : ops_(ops) {}
    ~ReplayReview() = default;
    ReplayReview(ReplayReview const&) = delete;
    ReplayReview& operator=(ReplayReview const&) = delete;
    struct Operations {
        ReviewOwner (*clone)(ReplayReview const*) noexcept;
        ir::Status (*consume)(ReplayReview*, ReplayReviewInput) noexcept;
        ir::Status (*finish)(ReplayReview const*) noexcept;
        void (*destroy)(ReplayReview*) noexcept;
    };
    template <class Box> static consteval Operations bind() {
        return {[](ReplayReview const* self) noexcept {
                    using Impl = std::remove_cv_t<std::remove_pointer_t<decltype(Box::get(self))>>;
                    static_assert(std::is_nothrow_copy_constructible_v<Impl>);
                    return image::create<ReplayReview, Impl>(*Box::get(self));
                },
                [](ReplayReview* self, ReplayReviewInput input) noexcept {
                    static_assert(noexcept(Box::get(self)->consume(ReplayReviewInput{})));
                    return Box::get(self)->consume(transfer::move(input));
                },
                [](ReplayReview const* self) noexcept {
                    static_assert(noexcept(Box::get(self)->finish()));
                    return Box::get(self)->finish();
                },
                Box::destroy};
    }

  public:
    ReviewOwner clone() const noexcept {
        return ops_->clone(this);
    }
    ir::Status consume(ReplayReviewInput input) noexcept {
        return ops_->consume(this, transfer::move(input));
    }
    ir::Status finish() const noexcept {
        return ops_->finish(this);
    }
};
// Projection copies fork the proof state, never share a mutable validator.
class ReplayReviewSlot {
    ReviewOwner value_;
    // Missing optional reviewer and failure to fork a bound proof differ.
    bool clone_failed_ = false;
    static ir::Status unavailable() noexcept {
        return ir::Error{ir::ErrorKind::limit, "model replay review copy unavailable"};
    }

  public:
    ReplayReviewSlot() = default;
    ReplayReviewSlot(ReplayReviewSlot const& other)
        : value_(other.value_ ? other.value_->clone() : nullptr),
          clone_failed_(other.clone_failed_ || (other.value_ && !value_)) {}
    ReplayReviewSlot(ReplayReviewSlot&&) noexcept = default;
    ReplayReviewSlot& operator=(ReplayReviewSlot const&) = delete;
    ReplayReviewSlot& operator=(ReplayReviewSlot&&) = delete;
    ir::Status consume(ReplayReviewInput input) noexcept {
        if (clone_failed_)
            return unavailable();
        return value_ ? value_->consume(transfer::move(input)) : ir::Status{};
    }
    ir::Status finish() const noexcept {
        if (clone_failed_)
            return unavailable();
        return value_ ? value_->finish() : ir::Status{};
    }
    bool bound() const noexcept {
        return clone_failed_ || bool(value_);
    }
    void bind(ReviewOwner value) noexcept {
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
struct ModelResponseHooks final {
    ir::Result<ir::Json> (*normalize_tool_input)(std::string, ir::Json) noexcept;
    bool (*requires_reasoning_signature)() noexcept;
    HookStart (*start)(ir::RequestRef) noexcept;
    ReviewOwner (*replay_review)() noexcept;
    ir::Status (*verify_accepted_replay)(AcceptedReplayInput) noexcept;
    template <class Impl> static consteval ModelResponseHooks bind() noexcept {
        return {&Impl::normalize_tool_input, &Impl::requires_reasoning_signature, &Impl::start,
                &Impl::replay_review, &Impl::verify_accepted_replay};
    }
};
using ModelHookAccess = lease::access::shared_access<ModelResponseHooks const>;
// Optional model-owned wire adaptation. Shapes transfer only the new
// owned item or root surface, and validate response items using read Lease.
// A model cannot mutate a sealed projection or the resident transport.
struct SocketReusePolicy {
    std::uint64_t max_age_ms;
};
struct ModelWirePolicy final {
    ir::Result<ir::Json> (*input_item)(ir::Json) noexcept;
    ir::Result<ir::Json> (*request_root)(ir::Json) noexcept;
    ir::Status (*validate_response_item)(lease::access::shared_access<ir::Json const>) noexcept;
    bool (*requires_completed_event)() noexcept;
    std::optional<SocketReusePolicy> (*socket_reuse)() noexcept;
    template <class Impl> static consteval ModelWirePolicy bind() noexcept {
        return {&Impl::input_item, &Impl::request_root, &Impl::validate_response_item,
                &Impl::requires_completed_event, &Impl::socket_reuse};
    }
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
  private:
    using Self = HttpIo;
    struct Operations {
        http::Admission (*submit)(Self*, http::Request) noexcept;
        http::NextAdmission (*next)(Self*, http::RequestId, http::ReceiverPin) noexcept;
        bool (*cancel)(Self*, http::RequestId) noexcept;
    };
    template <class> friend class ::pal::native_v1::IoPort;
    Operations const* const ops_;
    explicit HttpIo(Operations const* ops) noexcept : ops_(ops) {}
    ~HttpIo() = default;
    HttpIo(HttpIo const&) = delete;
    HttpIo& operator=(HttpIo const&) = delete;
    template <class Box> static consteval Operations bind() {
        return {[](Self* self, http::Request request) noexcept -> http::Admission {
                    static_assert(noexcept(Box::get(self)->submit(transfer::move(request))));
                    return Box::get(self)->submit(transfer::move(request));
                },
                [](Self* self, http::RequestId id,
                   http::ReceiverPin receiver) noexcept -> http::NextAdmission {
                    static_assert(noexcept(
                        Box::get(self)->next(transfer::move(id), transfer::move(receiver))));
                    return Box::get(self)->next(transfer::move(id), transfer::move(receiver));
                },
                [](Self* self, http::RequestId id) noexcept -> bool {
                    static_assert(noexcept(Box::get(self)->cancel(transfer::move(id))));
                    return Box::get(self)->cancel(transfer::move(id));
                }};
    }

  public:
    http::Admission submit(http::Request request) noexcept {
        return ops_->submit(this, transfer::move(request));
    }
    http::NextAdmission next(http::RequestId id, http::ReceiverPin receiver) noexcept {
        return ops_->next(this, transfer::move(id), transfer::move(receiver));
    }
    bool cancel(http::RequestId id) noexcept {
        return ops_->cancel(this, transfer::move(id));
    }
};
struct SocketIo {
  private:
    using Self = SocketIo;
    struct Operations {
        ws::Admission (*submit)(Self*, ws::Action, ws::ReceiverPin) noexcept;
        void (*shutdown)(Self*) noexcept;
        void (*destroy)(Self*) noexcept;
    };
    template <class, class> friend class image::Instance;
    friend struct image::Release<Self>;
    Operations const* const ops_;
    explicit SocketIo(Operations const* ops) noexcept : ops_(ops) {}
    ~SocketIo() = default;
    SocketIo(SocketIo const&) = delete;
    SocketIo& operator=(SocketIo const&) = delete;
    template <class Box> static consteval Operations bind() {
        return {
            [](Self* self, ws::Action action, ws::ReceiverPin receiver) noexcept -> ws::Admission {
                static_assert(noexcept(
                    Box::get(self)->submit(transfer::move(action), transfer::move(receiver))));
                return Box::get(self)->submit(transfer::move(action), transfer::move(receiver));
            },
            [](Self* self) noexcept -> void {
                static_assert(noexcept(Box::get(self)->shutdown()));
                return Box::get(self)->shutdown();
            },
            Box::destroy};
    }

  public:
    ws::Admission submit(ws::Action action, ws::ReceiverPin receiver) noexcept {
        return ops_->submit(this, transfer::move(action), transfer::move(receiver));
    }
    void shutdown() noexcept {
        return ops_->shutdown(this);
    }
};
using SocketOwner = image::Owner<SocketIo>;
using SocketCreation = std::variant<SocketOwner, ws::InitFailure>;
struct WebSocketIo {
  private:
    using Self = WebSocketIo;
    struct Operations {
        SocketCreation (*stage)(Self*, ws::Connect) noexcept;
    };
    template <class> friend class ::pal::native_v1::IoPort;
    Operations const* const ops_;
    explicit WebSocketIo(Operations const* ops) noexcept : ops_(ops) {}
    ~WebSocketIo() = default;
    WebSocketIo(WebSocketIo const&) = delete;
    WebSocketIo& operator=(WebSocketIo const&) = delete;
    template <class Box> static consteval Operations bind() {
        return {[](Self* self, ws::Connect connection) noexcept -> SocketCreation {
            static_assert(noexcept(Box::get(self)->stage(transfer::move(connection))));
            return Box::get(self)->stage(transfer::move(connection));
        }};
    }

  public:
    SocketCreation stage(ws::Connect connection) noexcept {
        return ops_->stage(this, transfer::move(connection));
    }
};

// Optional capabilities are bound once by the owner. A plain transport
// needs no closed-input slot, run index, or contiguous upload arena.
struct ExchangeStorage;
struct WireStorage {
  private:
    using Self = WireStorage;
    struct Operations {
        http::UploadChunk (*seal)(Self*, std::string);
        std::unique_ptr<http::UploadArena> (*reserve_upload)(Self*, std::size_t);
        ExchangeStorage* (*exchange_slot)(Self*) noexcept;
        void (*closed_run)(Self*, http::UploadChunk, std::vector<std::size_t>);
    };
    template <class> friend class ::pal::native_v1::IoPort;
    Operations const* const ops_;
    explicit WireStorage(Operations const* ops) noexcept : ops_(ops) {}
    ~WireStorage() = default;
    WireStorage(WireStorage const&) = delete;
    WireStorage& operator=(WireStorage const&) = delete;
    template <class Box> static consteval Operations bind() {
        Operations result{
            [](Self* self, std::string bytes) -> http::UploadChunk {
                return Box::get(self)->seal(transfer::move(bytes));
            },
            [](Self* self, std::size_t capacity) -> std::unique_ptr<http::UploadArena> {
                if constexpr (requires { Box::get(self)->reserve_upload(capacity); })
                    return Box::get(self)->reserve_upload(capacity);
                else
                    return {};
            },
            [](Self* self) noexcept -> ExchangeStorage* {
                if constexpr (requires { static_cast<ExchangeStorage*>(Box::get(self)); })
                    return static_cast<ExchangeStorage*>(Box::get(self));
                else
                    return nullptr;
            },
            nullptr};
        if constexpr (requires(Self* self, http::UploadChunk chunk, std::vector<std::size_t> ends) {
                          Box::get(self)->closed_run(transfer::move(chunk), transfer::move(ends));
                      })
            result.closed_run = [](Self* self, http::UploadChunk chunk,
                                   std::vector<std::size_t> ends) {
                Box::get(self)->closed_run(transfer::move(chunk), transfer::move(ends));
            };
        return result;
    }

  public:
    http::UploadChunk seal(std::string bytes) {
        return ops_->seal(this, transfer::move(bytes));
    }
    std::unique_ptr<http::UploadArena> reserve_upload(std::size_t capacity) {
        return ops_->reserve_upload(this, transfer::move(capacity));
    }
    ExchangeStorage* exchange_slot() noexcept {
        return ops_->exchange_slot(this);
    }
    bool observes_runs() const noexcept {
        return ops_->closed_run != nullptr;
    }
    void closed_run(http::UploadChunk chunk, std::vector<std::size_t> ends) {
        if (!observes_runs())
            std::terminate();
        return ops_->closed_run(this, transfer::move(chunk), transfer::move(ends));
    }
};
struct IoPorts {
    IoPort<HttpIo> http{};
    IoPort<WebSocketIo> websocket{};
    IoPort<WireStorage> wire_storage{};
    IoPort<security::SecretIo> secrets{};
};
}
