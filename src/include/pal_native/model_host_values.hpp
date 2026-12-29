#pragma once
#include "transfer.hpp"
#include "host_pin.hpp"
#include "pal_native/model_types.hpp"
#include "pal_native/keepalive_account_values.hpp"
#include "pal_native/cache_reminder_values.hpp"
#include "pal_native/cache_deadline_values.hpp"
#include "pal_native/paid_cache_deadline_values.hpp"
#include "pal_native/model_cache_lifetime.hpp"
#include "pal_native/model_binding_policy.hpp"
#include "pal_native/cache_anchor_values.hpp"
#include "pal_native/batch_series.hpp"
#include "pal_native/compact_admission_values.hpp"
#include "pal_native/compact_request.hpp"
#include "pal_native/model_registry_status.hpp"
#include "pal_native/replay_policy_values.hpp"
#include "pal_native/request_policy_values.hpp"
#include "pal_native/switch_advice.hpp"
#include "pal_native/model_settings_values.hpp"
#include "pal_native/cache_configuration_values.hpp"
#include "pal_native/endpoint_catalog_values.hpp"
#include "pal_native/endpoint_declaration_values.hpp"
#include "pal_native/model_usage_values.hpp"
#include "pal_native/model_retry_values.hpp"
#include <array>
#include <memory>
#include <optional>
#include <string_view>

namespace pal::native_v1::model {
struct HostAccessSelection {
    std::string image;
    ColdAccessSelection input;
};
// Selection is prepared on the model lane before the facade supplies its
// latest configuration identity for the final durable CAS.
struct HostSelectionPrepare {
    HostAccessSelection access;
    std::optional<std::string> expected_active;
    std::string level, digest;
    std::uint64_t generation = 0;
};
struct HostSelectionCommit {
    HostSelectionPrepare input;
    std::string timestamp;
};
// Explicit selection refers to the exact already admitted configuration.
// The Model lane supplies the existing cold access strategy descriptor.
struct HostBoundSelectionPrepare {
    replay::CatalogBinding target;
    std::optional<std::string> expected_active;
    std::string level;
};
struct HostBoundSelectionCommit {
    HostBoundSelectionPrepare input;
    std::string timestamp;
};
struct HostSelectionFinish {
    std::uint64_t ticket = 0;
    std::string digest, timestamp;
    std::uint64_t generation = 0;
    bool abort = false;
};
enum class HostSelectionCode { ok, busy, invalid, conflict, storage, effect, closed };
struct HostSelectionReceipt {
    HostSelectionCode code = HostSelectionCode::ok;
    std::uint64_t ticket = 0;
    bool access_settled = false, access_rearmed = false, keepalive_cleared = false,
         transport_retired = false, settings_committed = false, published = false;
    settings::SelectionReceipt setting{};
    std::optional<Failure> failure{};
};
struct HostGenerationRules {
    std::uint64_t output_limit;
    std::optional<ir::ReasoningContext> default_context;
    std::optional<std::vector<std::string>> allowed;
    std::string default_level;
    std::vector<std::string> declared{};
};
struct HostBudgetRules {
    std::uint64_t window, max_input, standard, watermark;
    bool counter;
};
struct HostRecoveryRules {
    bool enabled;
    std::uint64_t endpoint_default, upper, continuations;
};
// Native assembly/shape policy interprets the open cache options once.
// The committed observer identity is detached data, not cache evidence.
struct HostCacheReminderDeclaration {
    std::string mode, binding;
    bool paid_carrier_capture = false;
    bool cache_turn_plan = false;
};
struct HostCacheDeclaration {
    std::string provider, base_url;
    ir::Json options;
    std::optional<HostCacheReminderDeclaration> reminder{};
};
// Presentation of existing bound policy facts, not another replay guard.
struct HostPublicMetadataDeclaration {
    std::array<bool, 5> instructions;
    bool effort_relation;
    std::vector<replay::Binding> ordered_bindings;
    // Public display only, including a lossless opaque capability document.
    // No field in this descriptor grants provider or replay admission.
    std::optional<ir::Json> presentation;
};
struct MountInput {
    std::string image, endpoint_id, model_id, base_url, shape, scope, options, ca;
    std::vector<http::Header> headers;
    bool direct = false;
    std::string assembly_image, strategy_image;
    bool matches(MountInput const* other) const noexcept {
        return image == other->image && endpoint_id == other->endpoint_id &&
               model_id == other->model_id && base_url == other->base_url &&
               shape == other->shape && scope == other->scope && options == other->options &&
               ca == other->ca && headers == other->headers && direct == other->direct &&
               assembly_image == other->assembly_image && strategy_image == other->strategy_image;
    }
};
// A pin owns configuration values only, not endpoint publication or send authority.
class MountPin {
    friend class MountRequest;
    MountPin() = default;
    flux_foundry::lite_ptr<const MountInput> value_;

  public:
    explicit MountPin(MountInput value)
        : value_(flux_foundry::make_lite_ptr<const MountInput>(transfer::move(value))) {}
    bool valid() const noexcept {
        return bool(value_);
    }
    // Synchronous owner-local view, never retained.
    MountInput const* spec() const noexcept {
        return value_.get();
    }
};
class MountRequest {
    std::variant<MountInput, MountPin> value_;

  public:
    MountRequest() = default;
    explicit MountRequest(MountInput input) : value_(transfer::move(input)) {}
    explicit MountRequest(MountPin pin) : value_(transfer::move(pin)) {}
    bool valid() const noexcept {
        auto* pin = std::get_if<MountPin>(&value_);
        return !pin || pin->valid();
    }
    // Local implementation borrow, never returned across the owner boundary.
    MountInput const* spec() const noexcept {
        if (auto* input = std::get_if<MountInput>(&value_))
            return input;
        return std::get<MountPin>(value_).spec();
    }
    std::string_view endpoint() const noexcept {
        return valid() ? std::string_view(spec()->endpoint_id) : std::string_view{};
    }
    std::string_view model() const noexcept {
        return valid() ? std::string_view(spec()->model_id) : std::string_view{};
    }
    bool matches(MountPin old) const noexcept {
        if (!valid() || !old.valid())
            return false;
        if (auto* pin = std::get_if<MountPin>(&value_); pin && pin->value_ == old.value_)
            return true;
        return spec()->matches(old.spec());
    }
    MountPin retain() && {
        if (auto* pin = std::get_if<MountPin>(&value_))
            return std::exchange(*pin, MountPin{});
        return MountPin(std::exchange(std::get<MountInput>(value_), {}));
    }
};
// The selected SO owns this cold route declaration. No provider name
// or shape heuristic participates in resident compact selection.
enum class HostCompactMode { semantic_checkpoint, opaque_window };
struct HostCompactRoute {
    HostCompactMode mode;
    std::uint64_t visible_tokens;
    bool retain_tools = false;
    friend bool operator==(HostCompactRoute, HostCompactRoute) = default;
};
// Explicit human-approved portable semantic export. The target is a
// current committed catalogue binding, never provider submission authority.
struct HostPortableHandoff {
    replay::CatalogBinding target;
    std::uint64_t history_budget;
};
struct HostEndpointFacts {
    std::string endpoint, digest, replay_origin;
    bool stub = false, supports_effort_updates = false, portable_effort_updates = false;
    std::vector<std::pair<std::string, std::vector<std::string>>> effort_append;
    std::vector<std::string> declared_levels;
    std::optional<replay::Policy> replay_policy{};
    std::optional<HostGenerationRules> generation_rules{};
    std::optional<HostBudgetRules> budget_rules{};
    std::optional<bool> supports_vision{};
    std::optional<HostRecoveryRules> recovery_rules{};
    std::optional<HostCacheDeclaration> cache_declaration{};
    std::optional<HostPublicMetadataDeclaration> public_declaration{};
    std::optional<std::string> public_metadata{};
    std::optional<std::string> public_summary{};
    // Cold binding is published atomically with this catalogue row.
    std::optional<MountPin> mount{};
    std::optional<HostAccessSelection> access{};
    std::optional<HostCompactRoute> compact_route{};
    bool supports_streaming = false;
};
enum class HostCatalogueCompileCode { invalid, digest };
struct HostCatalogueCompileRefusal {
    HostCatalogueCompileCode code;
    std::string endpoint;
};
struct HostCatalogUpdate {
    std::uint64_t expected_generation = 0;
    std::vector<HostEndpointFacts> endpoints;
    bool require_bound_sources = false;
    std::optional<HostCatalogueCompileRefusal> compile_refusal{};
};
enum class HostCatalogCode {
    ok,
    invalid,
    stale,
    replay_conflict,
    busy,
    effect,
    closed,
    compile,
    compile_digest
};
struct HostCatalogReceipt {
    HostCatalogCode code = HostCatalogCode::ok;
    std::uint64_t generation = 0, before = 0, count = 0;
    std::vector<std::string> added{}, removed{};
    std::string refused{};
    bool keepalive_cleared = false, transports_retired = false;
    std::optional<Failure> failure{};
    // Ordered, bounded public descriptor JSON only. Absent for unbound catalogues.
    std::optional<std::vector<std::string>> public_summaries{};
};
// Passive capture on the catalogue owner. Only the public snapshot may
// cross the plugin boundary. The service retains the exact binding.
struct HostTextEndpointQuery {
    std::optional<std::string> preferred;
};
struct HostTextEndpoint {
    replay::CatalogBinding binding;
    std::string public_metadata;
};
struct HostTextEndpointReceipt {
    HostCatalogCode code;
    std::optional<HostTextEndpoint> endpoint{};
};
struct HostCatalogueRouteQuery {
    std::uint64_t generation;
    std::optional<std::string> preferred;
    bool requires_vision;
};
struct HostCatalogueRouteReceipt {
    HostCatalogCode code = HostCatalogCode::ok;
    std::optional<std::string> endpoint{};
};
struct HostCatalogueBindingReceipt {
    HostCatalogCode code = HostCatalogCode::ok;
    std::optional<replay::CatalogBinding> binding{};
    std::optional<HostCompactRoute> compact_route{};
    bool supports_streaming = false;
};
// Passive committed catalogue view. No settings refresh, endpoint activation
// or provider operation is performed by this query.
struct HostCatalogueViewQuery {
    std::uint64_t generation;
};
struct HostCatalogueViewEntry {
    std::string endpoint, model, shape;
    std::optional<std::string> public_summary{};
};
struct HostCatalogueViewReceipt {
    HostCatalogCode code = HostCatalogCode::ok;
    std::uint64_t generation = 0;
    std::optional<std::string> selected{}, effective{};
    std::vector<HostCatalogueViewEntry> entries{};
};
struct HostCatalogueMetadataReceipt {
    HostCatalogCode code = HostCatalogCode::ok;
    std::uint64_t generation = 0;
    std::optional<std::string> selected{};
    std::optional<std::string> snapshot{};
};
struct HostCatalogueCacheReceipt {
    HostCatalogCode code = HostCatalogCode::ok;
    std::uint64_t generation = 0;
    std::string snapshot{};
};
enum class HostCatalogueReminderReason : unsigned { observed, no_active_endpoint, cache_disabled };
struct HostCatalogueReminderQuery {
    std::uint64_t generation;
    double now;
};
struct HostCatalogueReminderReceipt {
    HostCatalogCode code = HostCatalogCode::ok;
    std::uint64_t generation = 0;
    HostCatalogueReminderReason reason = HostCatalogueReminderReason::observed;
    reminder::Receipt observation{};
};
// One lane receipt: persisted cache settings and the current committed
// observer. The latter is detached evidence, not timer admission.
struct HostCacheConfigurationObservation {
    cache_configuration::Receipt configuration;
    std::optional<HostCatalogueReminderReceipt> reminder;
    // Exact monotonic plan made by the same model lane at observation.
    // It is detached timing evidence, never paid-action authority.
    std::optional<reminder::DeadlineResult> deadline;
    std::optional<keepalive::DeadlineResult> paid_deadline;
};
struct HostCatalogueSettingsQuery {
    std::uint64_t generation;
    bool inventory;
    std::string timestamp;
};
struct HostCatalogueSettingsReceipt {
    HostCatalogCode code = HostCatalogCode::ok;
    settings::SelectionReceipt setting{};
    std::vector<std::string> rejected_allowed{};
    std::optional<std::string> cache_snapshot{};
};
struct HostCatalogueOutputQuery {
    std::uint64_t generation;
    std::optional<std::string> preferred;
    std::optional<std::uint64_t> requested;
    std::uint64_t fallback;
};
struct HostCatalogueOutputReceipt {
    HostCatalogCode code = HostCatalogCode::ok;
    std::optional<std::uint64_t> endpoint_limit{};
    std::uint64_t budget = 0;
};
struct HostCatalogueEffortRead {
    std::uint64_t generation;
    std::optional<std::string> preferred;
    bool inventory;
    std::string timestamp;
};
struct HostCatalogueEffortEntry {
    std::string endpoint, model;
    std::vector<std::string> levels;
    std::optional<std::string> effective;
    bool updates;
};
struct HostCatalogueEffortReadReceipt {
    HostCatalogCode code = HostCatalogCode::ok;
    settings::Reply storage{};
    std::vector<HostCatalogueEffortEntry> entries{};
    std::optional<std::string> rejected{};
    std::vector<std::string> allowed{};
};
struct HostCatalogueEffortCommit {
    std::uint64_t generation;
    std::optional<std::string> endpoint;
    std::string level, timestamp;
};
struct HostCatalogueEffortReceipt {
    HostCatalogCode code = HostCatalogCode::ok;
    std::optional<std::string> endpoint{};
    std::vector<std::string> levels{};
    settings::SelectionReceipt setting{};
};
struct HostCatalogReplayQuery {
    std::string endpoint, digest;
    std::uint64_t generation;
    std::optional<bool> effort_updates;
};
struct HostCatalogReplayReceipt {
    HostCatalogCode code = HostCatalogCode::ok;
    std::optional<replay::PolicyPin> pin{};
};
struct HostGenerationPolicyQuery {
    std::string endpoint, digest;
    std::uint64_t generation;
    policy::Request request;
    std::optional<std::uint64_t> authorized_output_ceiling;
    bool persist;
    std::string timestamp;
    std::optional<bool> effort_updates{};
};
struct HostGenerationPolicyReceipt {
    HostCatalogCode code = HostCatalogCode::ok;
    settings::Reply storage{};
    policy::RetainedDecision result{{policy::Code::invalid_limits}, {}};
    std::optional<replay::PolicyPin> replay_pin{};
};
struct HostCacheLifetimeQuery {
    std::string image;
    CacheLifetimeQuery query;
};
using HostCacheLifetimeReply = RegistryValue<CacheLifetime>;
struct HostBindingPolicyQuery {
    std::string image;
    BindingPolicyQuery query;
    std::string expected_image{};
};
using HostBindingPolicyReply = RegistryValue<BindingPolicy>;
// Host-only view of the model image's generic descriptor contract. The
// assembly/shape ABI is unchanged; private strategy options stay opaque.
struct HostTypedBindingPolicyReply {
    RegistryStatus status{};
    BindingPolicy value{};
    std::optional<std::vector<std::string>> effort_allowed{};
    std::vector<std::pair<std::string, std::vector<std::string>>> effort_append{};
    std::string diagnostic{};
};
// Trusted deployment registration. Persisted endpoint data contains
// logical identities only and cannot introduce executable paths.
struct ColdImageArtifact {
    std::string identity, path, revision;
};
struct ColdEndpointSelection {
    std::string endpoint, assembly, strategy;
    std::string ca;
    bool direct = false;
};
// Explicit declaration-authoritative deployment mode. SQLite supplies
// logical image names only; transport policy and executable paths remain
// in the trusted deployment. It is exclusive with per-endpoint selections.
struct ColdDeclaredTransport {
    std::string ca;
    bool direct = false;
};
struct HostEndpointPolicyQuery {
    endpoints::Query inventory;
    std::vector<ColdImageArtifact> shapes, assemblies, strategies;
    std::vector<ColdEndpointSelection> selections;
    std::uint64_t minimum = 1024, threshold = 1024, default_recovery_attempts = 3;
    std::optional<ColdDeclaredTransport> declared_transport;
};
struct HostEndpointPolicyRecord {
    endpoints::Declaration declaration;
    ColdImageArtifact shape, assembly, strategy;
    std::string ca;
    bool direct;
    std::string replay_origin, declaration_digest, configuration_digest;
    HostTypedBindingPolicyReply policy;
};
enum class HostEndpointPolicyCode {
    ok,
    storage,
    declaration,
    deployment,
    missing_image,
    assembly_refused,
    policy,
    digest,
    closed,
    busy
};
struct HostEndpointPolicyInventory {
    HostEndpointPolicyCode code = HostEndpointPolicyCode::ok;
    settings::Code storage = settings::Code::ok;
    int sqlite_code = 0;
    endpoints::DeclarationField field = endpoints::DeclarationField::none;
    RegistryStatus image_status{};
    std::string refused{}, diagnostic{};
    std::vector<HostEndpointPolicyRecord> rows{};
    explicit operator bool() const noexcept {
        return code == HostEndpointPolicyCode::ok;
    }
};
struct HostPersistedCatalogueQuery {
    std::uint64_t expected_generation;
    HostEndpointPolicyQuery policy;
};
using HostPersistedCatalogueReceipt = std::variant<HostCatalogReceipt, HostEndpointPolicyInventory>;
// Human-bound refresh preserves the already admitted model and effort;
// it cannot select a fallback or grant a new replay contract.
// expected_active == "" denotes an explicitly observed absent selection;
// the host must compare that exact absence against durable settings.
struct HostCatalogueRefreshQuery {
    HostPersistedCatalogueQuery candidate;
    std::string expected_active;
};
enum class HostCatalogueRefreshCode { ok, stale, busy, settings, policy, catalogue, post_commit };
struct HostCatalogueRefreshReceipt {
    HostCatalogueRefreshCode code;
    std::uint64_t generation;
    bool ready = false, published = false;
    std::optional<HostPersistedCatalogueReceipt> catalogue{};
    std::optional<settings::Reply> storage{};
    std::optional<settings::SelectionView> selection{};
};
class RecoveryBinding;
// Unlike immutable budget evidence, recovery transactions are lane-owned.
// Passing a pin extends lifetime only. Only the host loop advances a binding.
using RecoveryBindingRef = LanePin<RecoveryBinding>;
struct RecoveryPermit {
    RecoveryBindingRef binding;
    std::uint64_t ticket, attempt, upper;
    ir::ResponseRef previous;
};
struct RecoveryOptions {
    bool capture = false;
    std::optional<RecoveryPermit> continuation;
};
struct LeftKey {
    std::string endpoint, scope;
    friend auto operator<=>(LeftKey, LeftKey) = default;
};
struct LeftAccess {
    LeftKey key;
    std::uint64_t token = 0;
};
enum class LeftCode { ok, invalid, stale, capacity, syntax, schema, limit, exhausted };
struct LeftReceipt {
    LeftCode code = LeftCode::ok;
    std::string_view diagnostic{};
    std::uint64_t token = 0;
    std::size_t count = 0;
    explicit operator bool() const noexcept {
        return code == LeftCode::ok;
    }
};
enum class LeftChange { replace, append };
struct LeftUpdate {
    LeftAccess base;
    LeftChange change = LeftChange::replace;
    std::string segment;
    std::vector<replay::MessageSlot> message_slots{};
};
struct LeftSync {
    LeftAccess base;
    std::string preamble;
    ir::StableBatchList batches;
};
enum class PollRetire { closed, abandoned, unresolved };
enum class PollCode { ok, wrong_owner, unavailable, missing, busy, stale, overflow, io, refused };
struct PollStatus {
    PollCode code = PollCode::ok;
    int system = 0;
    explicit operator bool() const noexcept {
        return code == PollCode::ok;
    }
};
struct PollOpened {
    PollStatus status{};
    int fd = -1;
};
struct PollTicket {
    std::uint64_t value = 0;
    friend bool operator==(PollTicket, PollTicket) = default;
};
struct PollAdmission {
    PollStatus status{};
    PollTicket ticket{};
};
// Host-only receipt: the independently loaded shape ABI stays unchanged.
struct HostObservation {
    Observation value;
    ir::AssistantDeltaRef delta{};
    ir::AssistantPreviewRef preview{};
    std::size_t committed_count = 0;
    ir::AssistantDeltaRef linked_call{};
    RecoveryBindingRef recovery{};
    explicit HostObservation(Observation v, ir::AssistantDeltaRef d, ir::AssistantPreviewRef p,
                             std::size_t commits, ir::AssistantDeltaRef call,
                             RecoveryBindingRef binding) noexcept
        : value(transfer::move(v)), delta(transfer::move(d)), preview(transfer::move(p)),
          committed_count(commits), linked_call(transfer::move(call)),
          recovery(transfer::move(binding)) {}
    explicit HostObservation(Observation v) noexcept
        : HostObservation(transfer::move(v), {}, {}, 0, {}, {}) {}
};
struct PollTaken {
    PollStatus status{};
    std::optional<HostObservation> value{};
};
namespace budget {
enum class Code {
    ok,
    invalid,
    syntax,
    schema,
    limit,
    closed,
    capacity,
    effort_binding,
    window_schema,
    window_origin,
    opaque_binding,
    replay_payload,
    history_feature,
    request_feature,
    stale_catalog
};
struct Reply {
    Code code = Code::ok;
    std::string_view diagnostic{};
    std::uint64_t estimate = 0, growth = 0, baseline = 0;
    bool matched = false, uncertain = false, native_window = false;
    std::size_t prepared_stable = 0;
    explicit operator bool() const noexcept {
        return code == Code::ok;
    }
};
// Only cold configuration facts cross the owner boundary. The budget
// owner partitions by the actual admitted request's effective settings.
struct BoundaryProfile {
    std::uint64_t generation;
    std::string configuration;
    friend auto operator<=>(BoundaryProfile, BoundaryProfile) = default;
};
using BoundarySelection = std::variant<std::string, BoundaryProfile>;
// Typed projected request surface. Metadata owned by the facade never
// enters this budget/retained-model value; tools must be an owner pin or empty.
struct Surface {
    ir::Policy policy;
    std::optional<std::string> model_hint;
    std::string logical_scope_id, request_instructions;
    std::string suffix; // JSON array of newly authored messages only; empty means no suffix.
};
struct Input {
    LeftKey key;
    BoundarySelection boundary;
    std::string preamble;
    ir::StableBatchList stable;
    std::string right;
    replay::GuardRequest replay_policy{};
    ir::MessageBatch right_batch{};
    ir::ToolBatch frozen_tools{};
    ir::FrozenInput frozen_input{};
    std::vector<replay::MessageSlot> message_slots{};
    std::optional<ir::ResolvedPolicy> resolved_policy{};
    std::optional<Surface> surface{};
    ir::ActiveInput active_input{};
    std::uint64_t generation_call =
        0; // assigned on the FF catalogue lane, never decoded from request metadata
};
// Read-only switch advice consumes admitted history and fixed request
// views on one model lane. Neither input carries a generation permit.
struct SwitchAssessment {
    Input history, fixed;
    SwitchAdviceInput facts;
};
enum class SwitchStage { none, history, fixed };
struct SwitchAssessmentReply {
    Code code = Code::ok;
    std::string_view diagnostic{};
    SwitchStage stage = SwitchStage::none;
    SwitchAdviceReceipt advice{};
    std::size_t history_prepared{}, fixed_prepared{};
};
using Tokens = std::uint64_t;
struct Limits {
    Tokens window, max_input, reserved_output, safety_margin, standard, watermark;
    bool verify, counter, compact;
    bool catalogue_owned = false;
};
struct RecoveryFacts;
using RecoveryFactsRef = HostPin<RecoveryFacts>;
struct RecoverySeed {
    RecoveryFactsRef facts;
    Limits limits;
};
struct PlanningInput {
    Input request;
    Limits limits;
};
enum class CountAction { local, probe, required };
struct AdmissionBasis {
    Tokens generation_target{}, reserved_output{};
    friend bool operator==(AdmissionBasis, AdmissionBasis) = default;
};
struct Admission {
    bool compact_required;
    AdmissionBasis basis;
};
struct CountTerms {
    Tokens physical, target, premium_threshold, margin, estimate, growth;
    bool uncertain, required;
    AdmissionBasis admission{};
    friend bool operator==(CountTerms, CountTerms) = default;
};
struct Plan {
    Tokens physical{}, target{};
    bool premium{};
    CountAction count = CountAction::local;
    std::optional<CountTerms> terms{};
    std::optional<Admission> admission{};
};
struct Planned {
    Reply measured;
    Plan policy;
};
struct CountSettlement {
    Tokens input_tokens, target;
    bool premium;
    unsigned estimate_high = 0;
    std::optional<Failure> count_failure;
    std::optional<Admission> admission{};
};
struct SourcePrice {
    Tokens standard;
};
struct SourceTier {
    Tokens input_tokens;
    bool premium;
};
struct UsageFacts;
using UsagePrefix = HostPin<UsageFacts>;
struct MeasuredRequest {
    Reply reply;
    ir::RequestRef right{};
    std::string endpoint;
    UsagePrefix usage{};
    ir::ActiveInput active_input{};
    RecoveryFactsRef recovery{};
    std::optional<replay::CatalogBinding> catalog{};
    explicit MeasuredRequest(Reply result, ir::RequestRef request, std::string binding,
                             UsagePrefix prefix, ir::ActiveInput active,
                             RecoveryFactsRef facts) noexcept
        : reply(result), right(transfer::move(request)), endpoint(transfer::move(binding)),
          usage(transfer::move(prefix)), active_input(transfer::move(active)),
          recovery(transfer::move(facts)) {}
    explicit MeasuredRequest(Reply result) noexcept
        : MeasuredRequest(transfer::move(result), {}, {}, {}, {}, {}) {}

    MeasuredRequest(Code code, std::string_view diagnostic) noexcept : reply{code, diagnostic} {}
};
// Only a pending Count retains the measured suffix. Endpoint binding stays
// part of the ticket, including for requests without a published left.
struct CountSeed {
    std::string endpoint;
    ir::RequestRef right;
    CountTerms terms;
    ir::ActiveInput active_input{};
    std::optional<replay::CatalogBinding> catalog{};
    std::uint64_t generation_call = 0;
};
struct CountPlan {
    Planned plan;
    std::optional<CountSeed> seed;
};
struct GenerationBudget {
    CountPlan count;
    UsagePrefix usage{};
    GenerationBudget(CountPlan p, UsagePrefix u) noexcept
        : count(transfer::move(p)), usage(transfer::move(u)) {}
    GenerationBudget(Code error, std::string_view diagnostic) noexcept
        : count{{{error, diagnostic}, {}}, {}} {}
};
// Detached paid semantic-compaction identity. Preparation may validate
// this deadline without consuming the exact Book claim or carrier.
struct PaidHotCompact {
    keepalive::DeadlineKey key;
    double expires_at;
    friend bool operator==(PaidHotCompact, PaidHotCompact) = default;
};
enum class PaidHotCompactCheck { ok, stale, not_due, expired, unavailable, no_action };
struct GenerateSeed {
    std::string endpoint;
    ir::RequestRef right;
    SourcePrice source_price{};
    compact::Facts compact_facts{};
    ir::ActiveInput active_input{};
    std::optional<RecoverySeed> recovery{};
    std::optional<replay::CatalogBinding> catalog{};
    // Exact detached semantic compact prefix measured by the actual
    // catalogue lane. Ordinary/opaque legacy openings leave it empty.
    ir::FrozenInput semantic_prefix{};
    ir::FrozenInput opaque_prefix{};
    std::optional<HostPortableHandoff> semantic_handoff{};
    ir::FrozenInput opaque_successor{}; // exact detached fixed preamble and optional ordinary R
    std::optional<PaidHotCompact> hot_compact{};
};
struct PrepareGeneration {
    PlanningInput budget;
    bool retain_usage;
};
struct PreparedGeneration {
    GenerationBudget budget;
    std::optional<GenerateSeed> input;
    PreparedGeneration(GenerationBudget b, std::optional<GenerateSeed> i) noexcept
        : budget(transfer::move(b)), input(transfer::move(i)) {}
    PreparedGeneration(Code code, std::string_view why) noexcept : budget(code, why) {}
};
struct RememberUsage {
    UsagePrefix prefix;
    BoundarySelection boundary;
    std::string response;
    Tokens tokens;
    ir::ResponseRef response_pin{};
};
struct TerminalUsageReceipt {
    Reply reply;
    bool published = false;
};
struct CountResult {
    CountTerms terms;
    std::optional<Tokens> provider;
};
struct Decision {
    Code code = Code::ok;
    Tokens estimate{}, target{};
    bool premium{};
    // The conservative bound can reach five times the largest measured token count.
    unsigned estimate_high{};
    void add_to_estimate(Tokens increment) noexcept {
        auto previous = estimate;
        estimate += increment;
        estimate_high += estimate < previous;
    }
};
struct Remember {
    Input input;
    std::string response;
    std::uint64_t tokens = 0;
    ir::ResponseRef response_pin{};
};
}
namespace recovery {
enum class BudgetSource : std::uint8_t { local, provider, conservative };
struct BudgetReceipt {
    std::uint64_t ticket;
    bool admitted;
    budget::Tokens estimate, target;
    unsigned estimate_high;
    bool premium;
    BudgetSource source;
    std::optional<Failure> count_failure{};
    std::string instruction_id{};
};
using BudgetResult = std::variant<BudgetReceipt, Failure>;
}
using HostCountPolicy = std::variant<budget::CountTerms, budget::SourcePrice, compact::CountTerms>;
struct HostNumber {
    std::uint64_t value = 0;
};
struct GenerationCallBegin {
    HostCatalogueRouteQuery route;
    bool permit_refresh;
};
struct GenerationCallFailure {
    HostNumber id;
    retry::Input facts;
    bool invocation_started;
    std::optional<usage::Identity> unaccounted_attempt;
};
struct GenerationCallResume {
    HostNumber id;
    std::uint64_t generation;
};
struct GenerationCallRetire {
    HostNumber id;
};
using GenerationCallCommand = std::variant<GenerationCallBegin, GenerationCallFailure,
                                           GenerationCallResume, GenerationCallRetire>;
enum class GenerationCallCode : std::uint8_t {
    ok,
    no_endpoint,
    stale,
    invalid,
    capacity,
    accounting,
    closed,
    busy
};
enum class GenerationCallAction : std::uint8_t { none, admitted, refresh, failed, retired };
struct GenerationCallReceipt {
    GenerationCallCode code = GenerationCallCode::ok;
    GenerationCallAction action = GenerationCallAction::none;
    HostNumber id{};
    std::string endpoint{};
    retry::Reason reason = retry::Reason::unknown;
    bool provider_started = false;
};
struct DelayMilliseconds {
    std::uint32_t value = 0;
};
enum class DelayOutcome : std::uint8_t { elapsed, cancelled, failed };
struct DelayOpened {
    PollStatus status{};
    HostNumber id{};
    int fd = -1;
};
struct DelayTaken {
    PollStatus status{};
    DelayOutcome outcome = DelayOutcome::failed;
    int system = 0;
};

struct PollKey {
    HostNumber stream;
    PollTicket ticket;
};
struct RecoveryProjectionFacts {
    std::uint64_t left, right;
    bool active_generation;
    std::optional<LeftAccess> left_access;
};
enum class PromptDebugCode : std::uint8_t { not_requested, ok, encoding_failed, write_failed };
[[nodiscard]] constexpr bool prompt_debug_failed(PromptDebugCode value) noexcept {
    return value == PromptDebugCode::encoding_failed || value == PromptDebugCode::write_failed;
}
// Ordinary Resident generation reports this custody to the Dialogue owner.
// It is not a stream-close policy. The caller already owns the exact turn ID.
enum class HostCacheOwnership : std::uint8_t { none, dialogue_turn };
struct HostOpened {
    HostNumber id;
    std::uint64_t wire_bytes = 0;
    int poll_fd = -1;
    GenerationEvidence evidence{};
    std::optional<std::uint64_t> compact_marker_count{};
    bool retry_pending =
        false; // initial open was explicitly refused; first poll carries exact receipt
    std::optional<RecoveryProjectionFacts> recovery_projection{};
    PromptDebugCode debug_failure = PromptDebugCode::not_requested;
    HostCacheOwnership cache_ownership = HostCacheOwnership::none;
};
struct RetryOptions {
    std::uint32_t limit = 1;
    std::uint32_t entropy = 0;
};
struct AttemptRejected {
    std::string response_id;
    std::uint32_t index, delay_ms;
    std::uint8_t reason;
    Failure failure;
};
struct AttemptOpened {
    std::string response_id;
    std::uint32_t index;
    std::uint64_t wire_bytes;
    GenerationEvidence evidence;
};
using AttemptNotice = std::variant<AttemptRejected, AttemptOpened>;
struct EndpointIds {
    std::vector<std::string> values;
};
struct MountReply {
    RegistryStatus status{};
    http::PoolInitStatus pool{};
};
using HostGenerateResult = std::variant<HostOpened, Failure, MountReply>;
struct HostKeepaliveOpen {
    HostNumber token;
    std::string endpoint;
    std::uint32_t timeout_ms = 0;
    bool poll = false;
};
struct HostDropKeepalive {
    HostNumber token;
};
struct HostRequest {
    std::string endpoint, request;
    std::uint32_t timeout_ms = 0;
    ir::MessageBatch right_batch{};
    ir::ToolBatch frozen_tools{};
    ir::FrozenInput frozen_input{};
    std::vector<replay::MessageSlot> message_slots{};
    std::optional<ir::ResolvedPolicy> resolved_policy{};
    ir::ActiveInput active_input{};
};
struct HostCacheScope {
    std::string turn, frontier_turn;
    bool keepalive_requested = false;
    std::optional<HostNumber> compact_token{};
    std::optional<anchor::Context> anchor_context{};
};
struct HostRecoveryTransform {
    std::string endpoint;
    RecoveryTransform command;
    RecoveryBindingRef binding{};
};
enum class GenerationAccounting { none, human };
struct HostGenerate {
    HostRequest input;
    std::string response_id;
    bool stream = false;
    std::string expected_wire{};
    std::optional<MountRequest> mount{};
    bool poll = false;
    std::optional<LeftAccess> left{};
    std::optional<HostCacheScope> cache_scope{};
    GenerationContext context{};
    RetryOptions retry{};
    RecoveryOptions recovery{};
    std::optional<budget::RecoverySeed> recovery_budget{};
    std::optional<replay::CatalogBinding> catalog{};
    GenerationAccounting accounting = GenerationAccounting::none;
};
struct HostRecoveryGenerate {
    RecoveryPermit permit;
    std::string response_id;
    std::uint32_t timeout_ms;
    bool stream, poll;
    std::optional<HostCacheScope> cache_scope{};
    GenerationContext context{};
};
struct HostRecoveryBudgetProbe {
    RecoveryBindingRef binding;
    std::uint64_t ticket, attempt, upper;
    ir::ResponseRef previous;
    std::uint32_t timeout_ms;
    bool poll;
};
struct HostRecoveryBudgetFinish {
    RecoveryBindingRef binding;
    std::uint64_t ticket;
    bool cancelled;
};
using HostRecoveryBudgetOpening = std::variant<HostOpened, recovery::BudgetReceipt, Failure>;
// Logical recovery program: the lane owns the transaction and all budget /
// transform effects. Only physical-generation observer work crosses back.
struct HostRecoveryProgramStart {
    RecoveryBindingRef binding;
    RecoveryFragment first;
    bool explicit_present, explicit_truthy, explicit_true, discard;
    std::optional<std::uint64_t> authorized_ceiling;
    HostNumber generation_call{};
};
using HostRecoveryProgramStarted = std::variant<HostNumber, Failure>;
// Initial logical generation terminal is admitted only after the exact
// physical generation has joined. LENGTH hands off to the same recovery owner.
struct HostGenerationSettled {
    bool accepted;
    budget::TerminalUsageReceipt usage{};
};
using HostGenerationSettlement = std::variant<HostGenerationSettled, HostNumber, Failure>;
struct HostRecoveryProgramAdvance {
    HostNumber id;
    std::uint32_t timeout_ms;
    bool poll, cancelled;
    std::optional<RecoveryFragment> submitted;
};
class RecoveryClaim;
// Acquiring a claim updates the publication relation under its shared Lease.
using RecoveryClaimRef = LanePin<RecoveryClaim>;
struct HostRecoveryProposed {
    struct Proposal {
        RecoveryClaimRef claim;
        std::uint64_t ticket, attempt, upper;
        ir::ResponseRef previous;
    };
    Proposal permit;
    std::string instruction;
    std::optional<Completed> previous;
};
struct HostRecoveryFinished {
    std::optional<Completed> result;
    std::uint8_t event = 0; // none / succeeded / exhausted; observer only
    bool escalated = false;
    std::uint64_t attempt = 0, upper = 0;
    budget::TerminalUsageReceipt usage{};
};
using HostRecoveryProgramResult =
    std::variant<HostOpened, HostRecoveryProposed, HostRecoveryFinished, Failure>;
struct HostAux {
    HostRequest input;
    AuxKind kind;
    CountMode mode = CountMode::generation;
    std::uint64_t target = 0;
    std::optional<MountRequest> mount;
    bool poll = false;
    std::optional<LeftAccess> left;
    std::optional<replay::CatalogBinding> catalog{};
    HostNumber generation_count_call{};
};
using HostAuxResult =
    std::variant<HostOpened, Counted, Failure, MountReply, CompactionEvidence, compact::Step>;
struct HostBudgetCount {
    HostAux request;
    budget::CountTerms terms;
};
struct CountProjection {
    std::size_t skip{};
    std::string preamble{};
    ir::StableBatchList leading{};
    ir::MessageBatch active{};
    ir::FrozenInput detached{};
    ir::ActiveInput active_input{};
};
struct RetainedCount {
    budget::CountSeed seed;
    CountProjection projection;
    MountRequest mount;
    std::optional<LeftAccess> left;
    std::uint32_t timeout_ms;
    bool poll;
};
// Native ordinary count uses the already committed catalogue binding.
struct BoundRetainedCount {
    budget::CountSeed seed;
    CountProjection projection;
    std::uint32_t timeout_ms;
};
struct GenerateOpening {
    budget::GenerateSeed seed;
    CountProjection projection;
    MountRequest mount;
    std::optional<LeftAccess> left;
    std::uint32_t timeout_ms;
    bool poll;
};
struct RetainedGenerate {
    GenerateOpening opening;
    std::string response_id;
    bool stream;
    std::optional<HostCacheScope> cache_scope{};
    GenerationContext context{};
    RetryOptions retry{};
    RecoveryOptions recovery{};
};
// Explicit ordinary text path: endpoint configuration belongs to the
// committed catalogue, not the request producer.
struct BoundGenerateOpening {
    budget::GenerateSeed seed;
    CountProjection projection;
    std::uint32_t timeout_ms;
    bool poll;
};
struct BoundRetainedGenerate {
    BoundGenerateOpening opening;
    std::string response_id;
    bool stream;
};
// Explicit human ordinary/semantic compact generation; no tool surface
// or recovery program. Each kind still uses its existing bound admission.
enum class HumanGenerateKind {
    ordinary,
    semantic_compact,
    side_question,
    tool_transform,
    isolated_text
};
struct BoundHumanGenerate {
    BoundRetainedGenerate input;
    HumanGenerateKind kind = HumanGenerateKind::ordinary;
    bool prompt_debug = false;
    // Real ordinary turn identity; empty for transient/isolated operations.
    std::string cache_turn{};
    std::string sealed_round_through{};
};
struct RetainedAux {
    GenerateOpening opening;
    AuxKind kind;
    CountMode mode;
    std::uint64_t target;
};
struct OwnedCompactPair {
    GenerateOpening source;
    std::optional<GenerateOpening> pending;
    compact::AttemptId attempt;
};
struct OwnedCompactOpening {
    GenerateOpening opening;
    compact::AttemptId attempt;
    compact::OwnedOp operation;
};
namespace compact {
using DecimalRanges = std::vector<std::pair<std::uint32_t, std::uint32_t>>;
struct MarkerRoute {
    std::string model, origin, adapter;
    flux_foundry::lite_ptr<const DecimalRanges> decimals;
    std::string shape = "openai_response";
};
struct MarkerFacts {
    std::string endpoint, model, origin, adapter;
    std::optional<std::string> base, effective;
    std::string shape = "openai_response";
};
using MarkerResult = std::variant<replay::CompactMarkerPin, Failure>;
struct CompleteReplay {
    AttemptId attempt;
    std::optional<bool> same_adapter;
};
using ReplayCompleted = std::variant<replay::CompactMarkerPin, Step, Failure>;
struct CatalogueResult {
    replay::CompactOutputPin output;
    replay::CompactMarkerPin marker;
    std::uint64_t tokens;
    std::string endpoint, model;
    ir::Json usage;
};
using CatalogueCompleted = std::variant<CatalogueResult, Step, Failure>;
}
struct PrepareCompactGeneration {
    budget::PlanningInput budget;
    bool pending, tail;
    std::optional<compact::MarkerRoute> replay{};
};
struct PreparedCompactGeneration {
    budget::PreparedGeneration prepared;
    compact::AttemptId attempt{0};
};
using PreparedCompact = std::variant<PreparedCompactGeneration, Failure>;
struct CatalogueCompactIntent {
    bool pending, tail;
    std::optional<compact::MarkerRoute> replay{};
};
struct HostCatalogueSwitchQuery {
    HostGenerationPolicyQuery policy;
    budget::PlanningInput history;
    std::optional<budget::Input> fixed; // absent only for a fully materialized advice input
    bool handoff, incompatible;
};
struct HostCatalogueSwitchReceipt {
    HostGenerationPolicyReceipt admission;
    std::optional<budget::SwitchAssessmentReply> assessment{};
};
struct HostCataloguePreparation {
    HostGenerationPolicyQuery policy;
    budget::PlanningInput budget;
    bool retain_usage, retain_input, check_route, check_history;
    std::optional<CatalogueCompactIntent> compact{};
    HostNumber generation_call{};
    // Ordinary resident input must use the actual committed user selection.
    // Explicit task/side-turn endpoint requests leave this false.
    bool require_active_route = false;
    bool semantic_checkpoint = false;
    bool opaque_checkpoint = false;
    std::optional<HostPortableHandoff> portable_handoff{};
    ir::FrozenInput opaque_successor{};
    std::optional<budget::PaidHotCompact> hot_compact{};
};
struct HostCataloguePrepared {
    HostGenerationPolicyReceipt admission;
    std::optional<budget::PreparedGeneration> prepared{};
    compact::AttemptId attempt{0};
    std::optional<Failure> failure{};
    std::optional<budget::PaidHotCompactCheck> hot_compact{};
};
struct CompactStart {
    budget::GenerateSeed seed;
    bool pending, tail;
    std::optional<compact::MarkerRoute> replay{};
};
using CompactStarted = std::variant<compact::AttemptId, Failure>;
struct CompactCountOpening {
    GenerateOpening opening;
    compact::AttemptId attempt;
    compact::CountStage stage;
};
struct CatalogueSuccessorOpening {
    compact::AttemptId attempt;
    MountRequest mount;
    std::uint32_t timeout_ms;
    bool poll;
};
struct OwnedSuccessorOpening {
    compact::AttemptId attempt;
    MountRequest mount;
    std::string scope;
    budget::BoundarySelection boundary;
    replay::GuardRequest guard;
    budget::Limits limits;
    std::uint32_t timeout_ms;
    bool poll;
};
using OwnedSuccessorResult =
    std::variant<HostOpened, compact::CountReceipt, Failure, MountReply, budget::Reply>;
struct CompactProgramAdvance {
    compact::AttemptId attempt;
    std::optional<GenerateOpening> measured;
    std::uint32_t timeout_ms;
    bool start, submit, poll;
};
struct CompactNeedPending {};
struct CompactSubmitReady {};
using CompactProgramResult =
    std::variant<HostOpened, CompactNeedPending, CompactSubmitReady, compact::CatalogueResult,
                 Failure, MountReply, compact::Step, budget::Reply>;
// The selected catalogue owns the mount, adapter identity and native
// opaque compact attempt. The caller supplies only the exact retained
// detached prefix and explicit request-submission credit.
struct BoundOpaqueAdvance {
    compact::AttemptId attempt;
    std::optional<BoundGenerateOpening> start{};
    bool submit = false;
    GenerationAccounting accounting = GenerationAccounting::none;
    std::string debug_submission_id{}; // Only on the explicit submit credit.
};

using HostBudgetOpening = std::variant<HostOpened, budget::CountSettlement, Failure, MountReply,
                                       budget::SourceTier, compact::CountReceipt>;
struct OwnedCompactProposal {
    replay::CompactOutputPin output;
    replay::CompactMarkerPin marker;
    ir::Json usage, diagnostics;
};
static_assert(sizeof(OwnedCompactProposal) <= sizeof(HostObservation),
              "owned compact receipt must not enlarge common observation storage");
struct Observed
    : std::variant<HostObservation, budget::CountSettlement, budget::SourceTier,
                   compact::CountReceipt, OwnedCompactProposal, std::unique_ptr<AttemptNotice>> {
    using variant::variant;
    explicit Observed(Failure failure) : variant(HostObservation(transfer::move(failure))) {}
    HostObservation raw() && {
        if (auto* observation = std::get_if<HostObservation>(this))
            return std::exchange(*observation, HostObservation(Failure{}));
        if (auto* decision = std::get_if<budget::CountSettlement>(this)) {
            if (decision->count_failure)
                return HostObservation(*std::exchange(decision->count_failure, std::nullopt));
            return HostObservation(Counted{decision->input_tokens});
        }
        if (auto* tier = std::get_if<budget::SourceTier>(this))
            return HostObservation(Counted{tier->input_tokens});
        if (auto* proposal = std::get_if<OwnedCompactProposal>(this)) {
            // Explicit compatibility port: native observed consumers retain the pins.
            if (!proposal->output.value)
                return HostObservation(Failure{FailureKind::protocol,
                                               Extent::submitted,
                                               "missing owned compact output",
                                               {},
                                               nullptr,
                                               {}});
            return HostObservation(CompactionProposal{*proposal->output.value,
                                                      std::exchange(proposal->usage, {}),
                                                      std::exchange(proposal->diagnostics, {})});
        }
        if (auto* count = std::get_if<compact::CountReceipt>(this))
            return HostObservation(Counted{count->input_tokens});
        return HostObservation(Failure{FailureKind::unsupported,
                                       Extent::unknown,
                                       "logical retry receipt requires typed observation",
                                       {},
                                       nullptr,
                                       {}});
    }
};
struct ObservedPoll {
    PollStatus status{};
    std::optional<Observed> value{};
    PollTaken raw() && {
        return {status,
                value ? std::optional{(*std::exchange(value, std::nullopt)).raw()} : std::nullopt};
    }
};
// Native resident consumers await these exact operation receipts on
// their own FF/uv lane. No Python event loop or synchronous wait is required.
struct AsyncObserve {
    HostNumber stream;
    bool logical_poll = false;
};
struct AsyncClose {
    HostNumber stream;
};
enum class OpaqueDebugOutcome : std::uint8_t { proposal, refused, cancelled, unavailable };
struct AsyncHumanClose {
    HostNumber stream;
    bool prompt_debug = false;
    ir::ResponseRef response{};
    Extent extent = Extent::unknown;
    std::string response_id;
    std::optional<OpaqueDebugOutcome> opaque_outcome{};
    bool retain_cache = false;
};
struct HumanCloseReceipt {
    CloseResult physical;
    usage::Reply accounting{usage::Code::unavailable};
    PromptDebugCode debug_failure = PromptDebugCode::not_requested;
    std::optional<CacheRetireResult> cache_retirement{};
};
struct AsyncCancel {
    HostNumber stream;
};
struct AsyncAccept {
    HostNumber stream;
};
// Fixed economic action: the caller supplies only previously observed
// deadline identity; the Model lane owns the physical request and policy.
struct PaidHeartbeat {
    keepalive::DeadlineKey key;
    double expires_at;
};
enum class PaidHeartbeatCode { refused, busy, not_due, renewed, stopped, failed };
struct PaidHeartbeatReceipt {
    PaidHeartbeatCode code = PaidHeartbeatCode::refused;
    Extent extent = Extent::not_submitted;
    std::optional<keepalive::DeadlineRefusal> refusal{};
    keepalive::Receipt account{};
    usage::Code accounting = usage::Code::unavailable;
    bool accounted = false;
    std::optional<Failure> failure{}, physical_cleanup{}, carrier_cleanup{};
    std::optional<usage::Reply> accounting_observation{};
};
struct PaidHeartbeatCancel {
    keepalive::DeadlineKey key;
};
// Admission of cancellation intent is not physical completion.
struct PaidHeartbeatCancelReceipt {
    bool accepted = false;
};
// Explicit human control operations share the existing model-lane owners.
// No arbitrary repository write or model-generated control invocation.
using ModelControlInput =
    std::variant<settings::Configure, HostCatalogueSettingsQuery, HostCatalogueViewQuery,
                 HostCatalogueEffortRead, HostCatalogueEffortCommit, HostCatalogueSwitchQuery,
                 HostSelectionCommit, HostBoundSelectionCommit, HostCatalogueRouteQuery,
                 HostCatalogueRefreshQuery, cache_configuration::Command, HostTextEndpointQuery>;
using ModelControlResult =
    std::variant<settings::Reply, HostCatalogueSettingsReceipt, HostCatalogueViewReceipt,
                 HostCatalogueEffortReadReceipt, HostCatalogueEffortReceipt,
                 HostCatalogueSwitchReceipt, HostSelectionReceipt, HostCatalogueBindingReceipt,
                 HostCatalogueRefreshReceipt, HostCacheConfigurationObservation,
                 HostTextEndpointReceipt>;
using ModelAsyncInput =
    std::variant<HostCataloguePreparation, RetainedGenerate, AsyncObserve, AsyncClose, AsyncCancel,
                 AsyncAccept, ModelControlInput, BoundRetainedGenerate, BoundOpaqueAdvance,
                 compact::Finish, BoundHumanGenerate, AsyncHumanClose, BoundRetainedCount,
                 PaidHeartbeat, PaidHeartbeatCancel, RetireCacheTurn>;
using ModelAsyncResult =
    std::variant<HostCataloguePrepared, HostGenerateResult, Observed, CloseResult, CancelResult,
                 ModelControlResult, CompactProgramResult, compact::FailureDisposition,
                 HumanCloseReceipt, HostBudgetOpening, PaidHeartbeatReceipt,
                 PaidHeartbeatCancelReceipt, CacheRetireResult>;
struct ModelAsyncTicket {
    std::uint64_t owner{};
    std::size_t slot{};
    PollTicket operation{};
    friend bool operator==(ModelAsyncTicket, ModelAsyncTicket) = default;
};
struct ModelAsyncOpened {
    PollStatus status{};
    ModelAsyncTicket ticket{};
    int fd = -1;
};
struct ModelAsyncTaken {
    PollStatus status{};
    std::optional<ModelAsyncResult> value{};
};
struct HostCompact {
    HostRequest input;
    std::uint64_t target = 0;
};
enum class HostInitCode { ok, thread, loop, executor, identity };
struct HostInit {
    HostInitCode code = HostInitCode::thread;
    int system = 0;
    explicit operator bool() const noexcept {
        return code == HostInitCode::ok;
    }
};
inline Failure host_failure(FailureKind kind, Extent extent, std::string diagnostic) {
    return {kind, extent, transfer::move(diagnostic), {}, nullptr, {}};
}
inline Failure host_failure(FailureKind kind) {
    return host_failure(kind, Extent::not_submitted, {});
}

inline Failure host_failure(FailureKind kind, Extent extent) {
    return host_failure(kind, extent, {});
}

}
